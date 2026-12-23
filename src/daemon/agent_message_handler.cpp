#include "agent_message_handler.hpp"

#include <algorithm>
#include <iostream>
#include <spectra/logger.hpp>
#include <spectra/window_defaults.hpp>
#include <unordered_map>

#include "../ipc/codec.hpp"

#ifndef _WIN32
    #include <csignal>
    #include <unistd.h>
#endif

namespace spectra::daemon
{

HandleResult handle_hello(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto       hello = ipc::decode_hello(msg.payload);
    ClientType ctype = ClientType::AGENT;
    // Another protocol major version: say why, then drop the connection.
    if (hello)
    {
        if (const auto reason = ipc::protocol_mismatch_reason(*hello))
        {
            std::cerr << "[spectra-backend] HELLO refused (build=" << hello->agent_build
                      << "): " << *reason << "\n";
            send_resp_err(*slot.conn,
                          ctx.graph.session_id(),
                          msg.header.request_id,
                          ipc::ERR_PROTOCOL_VERSION,
                          *reason);
            return HandleResult::EraseAndContinue;
        }
    }
    if (hello)
    {
        ctype = classify_client(*hello);
        std::cerr << "[spectra-backend] HELLO from "
                  << (ctype == ClientType::PYTHON      ? "python"
                      : ctype == ClientType::APP       ? "app"
                      : ctype == ClientType::PUBLISHER ? "publisher"
                                                       : "agent")
                  << " (build=" << hello->agent_build << ", client_type=" << hello->client_type
                  << ")\n";
    }

    slot.client_type = ctype;
    if (ctype == ClientType::APP)
        slot.is_source_client = true;

    // Python clients and app clients are NOT render agents —
    // don't add them to the session graph.
    ipc::WindowId wid = ipc::INVALID_WINDOW;
    if (ctype == ClientType::AGENT)
    {
        // Try to claim a pre-registered agent slot (created by
        // STATE_SNAPSHOT or REQ_DETACH_FIGURE handlers).
        // If none available, register as a brand-new agent.
        wid = ctx.graph.claim_pending_agent(slot.conn->fd());
        if (wid == ipc::INVALID_WINDOW)
            wid = ctx.graph.add_agent(0, slot.conn->fd());
    }
    slot.window_id      = wid;
    slot.handshake_done = true;

    // Send WELCOME
    ipc::WelcomePayload wp;
    wp.session_id     = ctx.graph.session_id();
    wp.window_id      = wid;
    wp.process_id     = static_cast<ipc::ProcessId>(::getpid());
    wp.heartbeat_ms   = 5000;
    wp.mode           = "multiproc";
    wp.protocol_major = ipc::PROTOCOL_MAJOR;
    wp.protocol_minor = ipc::PROTOCOL_MINOR;

    ipc::Message reply;
    reply.header.type        = ipc::MessageType::WELCOME;
    reply.header.session_id  = wp.session_id;
    reply.header.window_id   = wid;
    reply.payload            = ipc::encode_welcome(wp);
    reply.header.payload_len = static_cast<uint32_t>(reply.payload.size());
    slot.conn->send(reply);

    // A window that was closed before its agent connected: close it now.
    if (ctype == ClientType::AGENT && ctx.closing_windows.erase(wid) > 0)
    {
        send_close_window(*slot.conn, wid, ctx.graph.session_id(), "closed before start");
        return HandleResult::Continue;
    }

    // For agents: send figure assignments and state snapshot
    if (ctype == ClientType::AGENT)
    {
        auto assigned = ctx.graph.figures_for_window(wid);
        if (!assigned.empty())
        {
            send_assign_figures(*slot.conn, wid, ctx.graph.session_id(), assigned, assigned[0]);
        }

        send_figures(*slot.conn, wid, ctx.graph.session_id(), ctx.store, ctx.feed, assigned);

        std::cerr << "[spectra-backend] Assigned window_id=" << wid << " with " << assigned.size()
                  << " figures\n";
    }
    return HandleResult::Continue;
}

HandleResult handle_heartbeat(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& /*msg*/)
{
    if (slot.window_id != ipc::INVALID_WINDOW)
        ctx.graph.heartbeat(slot.window_id);
    return HandleResult::Continue;
}

HandleResult handle_req_create_window(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    std::cerr << "[spectra-backend] REQ_CREATE_WINDOW from window=" << slot.window_id << "\n";

    pid_t pid = ctx.proc_mgr.spawn_agent();
    if (pid > 0)
    {
        std::cerr << "[spectra-backend] Spawned new agent pid=" << pid << "\n";
        send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id, slot.window_id);
    }
    else
    {
        std::cerr << "[spectra-backend] Failed to spawn agent\n";
        send_resp_err(*slot.conn,
                      ctx.graph.session_id(),
                      msg.header.request_id,
                      500,
                      "Failed to spawn agent");
    }
    return HandleResult::Continue;
}

HandleResult handle_req_close_window(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto          close_req  = ipc::decode_req_close_window(msg.payload);
    ipc::WindowId target_wid = slot.window_id;
    if (close_req && close_req->window_id != ipc::INVALID_WINDOW)
        target_wid = close_req->window_id;

    std::cerr << "[spectra-backend] REQ_CLOSE_WINDOW window=" << target_wid
              << " reason=" << (close_req ? close_req->reason : "unknown") << "\n";

    // Remove agent from graph, get orphaned figures
    auto orphaned = ctx.graph.remove_agent(target_wid);

    // Redistribute orphaned figures to first remaining agent
    if (!orphaned.empty())
    {
        auto remaining = ctx.graph.all_window_ids();
        if (!remaining.empty())
        {
            auto target = remaining[0];
            for (auto fid : orphaned)
                ctx.graph.assign_figure(fid, target);

            std::cerr << "[spectra-backend] Redistributed " << orphaned.size()
                      << " figures to window=" << target << "\n";

            auto figs = ctx.graph.figures_for_window(target);
            for (auto& c : ctx.clients)
            {
                if (c.window_id == target && c.conn)
                {
                    send_assign_figures(*c.conn,
                                        target,
                                        ctx.graph.session_id(),
                                        figs,
                                        figs.empty() ? 0 : figs[0]);
                    break;
                }
            }
        }
        else
        {
            std::cerr << "[spectra-backend] No remaining agents for " << orphaned.size()
                      << " orphaned figures\n";
        }
    }

    // Send CMD_CLOSE_WINDOW to the target agent
    if (target_wid == slot.window_id)
    {
        send_close_window(*slot.conn, target_wid, ctx.graph.session_id(), "close_ack");
        slot.conn->close();
        return HandleResult::EraseAndContinue;
    }

    // Close a different window
    for (auto& c : ctx.clients)
    {
        if (c.window_id == target_wid && c.conn)
        {
            send_close_window(*c.conn, target_wid, ctx.graph.session_id(), "close_ack");
            c.conn->close();
            break;
        }
    }
    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);

    return HandleResult::Continue;
}

HandleResult handle_req_detach_figure(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    auto detach = ipc::decode_req_detach_figure(msg.payload);
    if (!detach)
        return HandleResult::Continue;

    std::cerr << "[spectra-backend] REQ_DETACH_FIGURE: figure=" << detach->figure_id
              << " from window=" << detach->source_window_id << " → new window at ("
              << detach->screen_x << "," << detach->screen_y << ")\n";

    // Verify the figure exists
    if (!ctx.store.has_figure(detach->figure_id))
    {
        std::cerr << "[spectra-backend] Figure " << detach->figure_id
                  << " not found, ignoring detach\n";
        return HandleResult::Continue;
    }

    // Remove figure from source agent in session graph
    ctx.graph.unassign_figure(detach->figure_id, detach->source_window_id);

    // Notify source agent to remove the figure
    {
        ipc::CmdRemoveFigurePayload rm;
        rm.window_id = detach->source_window_id;
        rm.figure_id = detach->figure_id;
        ipc::Message rm_msg;
        rm_msg.header.type        = ipc::MessageType::CMD_REMOVE_FIGURE;
        rm_msg.header.session_id  = ctx.graph.session_id();
        rm_msg.header.window_id   = detach->source_window_id;
        rm_msg.payload            = ipc::encode_cmd_remove_figure(rm);
        rm_msg.header.payload_len = static_cast<uint32_t>(rm_msg.payload.size());
        for (auto& c : ctx.clients)
        {
            if (c.window_id == detach->source_window_id && c.conn)
            {
                c.conn->send(rm_msg);
                break;
            }
        }
    }

    // Spawn a new agent process for the detached figure.
    auto new_wid = ctx.graph.add_agent(0, -1);
    ctx.graph.assign_figure(detach->figure_id, new_wid);
    ctx.graph.heartbeat(new_wid);

    std::cerr << "[spectra-backend] Spawning new agent for detached figure, window=" << new_wid
              << "\n";

    ctx.proc_mgr.spawn_agent_for_window(new_wid);

    send_resp_ok(*slot.conn, ctx.graph.session_id(), msg.header.request_id);
    return HandleResult::Continue;
}

HandleResult handle_evt_window(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& /*msg*/)
{
    // Agent reports window event (e.g. close_requested)
    std::cerr << "[spectra-backend] EVT_WINDOW from window=" << slot.window_id << "\n";

    if (slot.window_id != ipc::INVALID_WINDOW)
    {
        auto orphaned = ctx.graph.remove_agent(slot.window_id);
        std::cerr << "[spectra-backend] Agent closed (window=" << slot.window_id
                  << ", orphaned_figures=" << orphaned.size() << ")\n";

        // Notify Python clients about closed figures
        for (auto fid : orphaned)
            notify_python_window_closed(ctx, fid, slot.window_id, "user_close");

        // Redistribute orphaned figures
        redistribute_orphaned_figures(ctx, orphaned);
    }
    slot.conn->close();
    return HandleResult::EraseAndContinue;
}

HandleResult handle_evt_input(DaemonContext& ctx, ClientSlot& /*slot*/, const ipc::Message& msg)
{
    auto input = ipc::decode_evt_input(msg.payload);
    if (!input)
        return HandleResult::Continue;

    // All model mutations go through the backend's FigureStore.
    ipc::StateDiffPayload diff;
    auto                  base_rev = ctx.store.revision();

    switch (input->input_type)
    {
        case ipc::EvtInputPayload::InputType::SCROLL:
        {
            double x_min = 0, x_max = 0, y_min = 0, y_max = 0;
            if (ctx.store.accepts_requests(input->figure_id)
                && ctx.store.get_axis_limits(input->figure_id,
                                             input->axes_index,
                                             x_min,
                                             x_max,
                                             y_min,
                                             y_max))
            {
                double zoom = 1.0 - input->y * 0.1;
                if (zoom < 0.1)
                    zoom = 0.1;
                if (zoom > 10.0)
                    zoom = 10.0;
                // Zooming by hand stops a topic-fed axes from following its data.
                ctx.store.set_follow_data(input->figure_id, input->axes_index, false);
                double cx = (x_min + x_max) * 0.5;
                double cy = (y_min + y_max) * 0.5;
                double hw = (x_max - x_min) * 0.5 * zoom;
                double hh = (y_max - y_min) * 0.5 * zoom;
                auto   op = ctx.store.set_axis_limits(input->figure_id,
                                                    input->axes_index,
                                                    cx - hw,
                                                    cx + hw,
                                                    cy - hh,
                                                    cy + hh);
                diff.ops.push_back(op);
            }
            break;
        }

        case ipc::EvtInputPayload::InputType::KEY_PRESS:
        {
            if (input->key == 'G' || input->key == 'g')
            {
                bool cur = false;
                if (ctx.store.accepts_requests(input->figure_id)
                    && ctx.store.get_grid_visible(input->figure_id, input->axes_index, cur))
                {
                    auto op = ctx.store.set_grid_visible(input->figure_id, input->axes_index, !cur);
                    diff.ops.push_back(op);
                }
            }
            break;
        }

        case ipc::EvtInputPayload::InputType::KEY_RELEASE:
        case ipc::EvtInputPayload::InputType::MOUSE_BUTTON:
        case ipc::EvtInputPayload::InputType::MOUSE_MOVE:
            // Reserved for future interaction (pan, selection, etc.)
            break;
    }

    // Broadcast STATE_DIFF to ALL agents (including sender)
    if (!diff.ops.empty())
    {
        diff.base_revision = base_rev;
        diff.new_revision  = ctx.store.revision();
        broadcast_diff_to_all(ctx, diff);
    }
    return HandleResult::Continue;
}

HandleResult handle_state_snapshot(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    // App client pushes its figures to the backend.
    auto incoming = ipc::decode_state_snapshot(msg.payload);
    if (!incoming || incoming->figures.empty())
    {
        std::cerr << "[spectra-backend] STATE_SNAPSHOT: empty or decode failed\n";
        return HandleResult::Continue;
    }

    std::cerr << "[spectra-backend] STATE_SNAPSHOT: received " << incoming->figures.size()
              << " figure(s) from app\n";

    auto new_ids = ctx.store.load_snapshot(*incoming);

    // Figures the app sent as documents (protocol 2) come as stubs here.
    for (size_t i = 0; i < new_ids.size(); ++i)
    {
        const uint64_t app_id = incoming->figures[i].figure_id;
        slot.app_ids[app_id]  = new_ids[i];
        auto doc              = slot.unclaimed_documents.find(app_id);
        if (doc != slot.unclaimed_documents.end())
            ctx.store.attach_document(new_ids[i], std::move(doc->second));
    }
    slot.unclaimed_documents.clear();

    // Register all figures in session graph
    for (size_t i = 0; i < new_ids.size(); ++i)
    {
        const auto& fig = incoming->figures[i];
        ctx.graph.register_figure(new_ids[i],
                                  fig.title.empty() ? default_figure_title(i + 1) : fig.title);
    }

    slot.app_figures.insert(slot.app_figures.end(), new_ids.begin(), new_ids.end());

    // Group figures by window_group and spawn one agent per group.
    std::unordered_map<uint32_t, std::vector<size_t>> groups;
    std::vector<size_t>                               ungrouped;
    for (size_t fi = 0; fi < new_ids.size(); ++fi)
    {
        uint32_t wg = incoming->figures[fi].window_group;
        if (wg != 0)
            groups[wg].push_back(fi);
        else
            ungrouped.push_back(fi);
    }

    // Spawn one agent per group
    for (auto& [wg, fig_indices] : groups)
    {
        auto pre_wid = ctx.graph.add_agent(0, -1);
        for (size_t fi : fig_indices)
            ctx.graph.assign_figure(new_ids[fi], pre_wid);
        ctx.graph.heartbeat(pre_wid);

        pid_t pid = ctx.proc_mgr.spawn_agent();
        if (pid <= 0)
        {
            std::cerr << "[spectra-backend] Failed to spawn agent for group " << wg << "\n";
        }
        else
        {
            std::cerr << "[spectra-backend] Spawned agent pid=" << pid << " for group " << wg
                      << " with " << fig_indices.size() << " figure(s)"
                      << " (pre-assigned window=" << pre_wid << ")\n";
        }
    }

    // Spawn one agent per ungrouped figure
    for (size_t fi : ungrouped)
    {
        auto pre_wid = ctx.graph.add_agent(0, -1);
        ctx.graph.assign_figure(new_ids[fi], pre_wid);
        ctx.graph.heartbeat(pre_wid);

        pid_t pid = ctx.proc_mgr.spawn_agent();
        if (pid <= 0)
        {
            std::cerr << "[spectra-backend] Failed to spawn agent for figure " << new_ids[fi]
                      << "\n";
        }
        else
        {
            std::cerr << "[spectra-backend] Spawned agent pid=" << pid << " for figure "
                      << new_ids[fi] << " (pre-assigned window=" << pre_wid << ")\n";
        }
    }
    return HandleResult::Continue;
}

HandleResult handle_state_diff(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    // Decode, apply to the FigureStore, and forward.
    auto incoming_diff = ipc::decode_state_diff(msg.payload);
    if (!incoming_diff || incoming_diff->ops.empty())
        return HandleResult::Continue;
    if (slot.is_source_client)
        for (auto& op : incoming_diff->ops)
            if (const auto id = slot.app_ids.find(op.figure_id); id != slot.app_ids.end())
                op.figure_id = id->second;

    auto base_rev = ctx.store.revision();
    for (const auto& op : incoming_diff->ops)
        ctx.store.apply_diff_op(op);

    ipc::StateDiffPayload fwd_diff;
    fwd_diff.ops           = incoming_diff->ops;
    fwd_diff.base_revision = base_rev;
    fwd_diff.new_revision  = ctx.store.revision();

    // App → windows; a window's own change → the other windows (as
    // documents) and the app.
    if (slot.is_source_client)
    {
        publish_to_windows(ctx, fwd_diff);
        return HandleResult::Continue;
    }
    publish_to_windows(ctx, fwd_diff, slot.window_id);
    for (auto& c : ctx.clients)
    {
        if (!c.conn || !c.handshake_done || !c.is_source_client)
            continue;
        // An app gets the knobs, and what concerns its own figures, by its ids.
        ipc::StateDiffPayload own = fwd_diff;
        std::erase_if(own.ops,
                      [&](ipc::DiffOp& op)
                      {
                          if (op.type == ipc::DiffOp::Type::SET_KNOB_VALUE)
                              return false;
                          for (const auto& [app_id, id] : c.app_ids)
                          {
                              if (id != op.figure_id)
                                  continue;
                              op.figure_id = app_id;
                              return false;
                          }
                          return true;
                      });
        if (!own.ops.empty())
            send_state_diff(*c.conn, c.window_id, ctx.graph.session_id(), own);
    }
    return HandleResult::Continue;
}

HandleResult handle_document_message(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    if (!slot.is_source_client)
        return HandleResult::Continue;   // only an app pushes its figures
    auto event = slot.documents.receive(msg);
    if (!event)
        return HandleResult::Continue;

    using Kind          = ipc::DocumentReceiver::Event::Kind;
    const auto     sid  = ctx.graph.session_id();
    const uint64_t from = event->document.figure_id;   // the app's id
    const auto     own  = slot.app_ids.find(from);
    // Until the app's STATE_SNAPSHOT lists the figure.
    const bool     unclaimed = own == slot.app_ids.end();
    const uint64_t id        = unclaimed ? from : own->second;
    event->document.figure_id = id;
    if (unclaimed && event->kind != Kind::Full)
        return HandleResult::Continue;

    // The windows that show figure id get what the model accepted.
    auto forward = [&](auto&& send_to)
    {
        for (auto& c : ctx.clients)
        {
            if (!c.conn || !c.handshake_done || c.is_source_client)
                continue;
            const auto shown = ctx.graph.figures_for_window(c.window_id);
            if (std::find(shown.begin(), shown.end(), id) != shown.end())
                send_to(c);
        }
    };

    // A window that does not read gets the figure's state when it does, not
    // every message until then.
    auto hold = [&]() -> HeldAppChange*
    {
        const auto it = ctx.held_app_changes.find(id);
        if (it != ctx.held_app_changes.end())
            return &it->second;
        return windows_ready(ctx, id) ? nullptr : &ctx.held_app_changes[id];
    };

    switch (event->kind)
    {
        case Kind::Full:
            if (event->series_from)
            {
                // The backend's own message to windows: an app sends whole
                // figures.
                SPECTRA_LOG_WARN("daemon", "an app sent a kept-samples document; ignored");
                break;
            }
            if (unclaimed)
            {
                slot.unclaimed_documents[from] = std::move(event->document);
                break;
            }
            // A structure change of a figure the windows have.
            ctx.store.attach_document(id, event->document);
            if (HeldAppChange* held = hold())
            {
                held->whole = true;
                break;
            }
            forward(
                [&](ClientSlot& c)
                {
                    for (const auto& m : ipc::document_messages(event->document,
                                                                sid,
                                                                c.window_id,
                                                                ctx.store.revision()))
                        c.conn->send(m);
                });
            break;
        case Kind::Properties:
            if (!ctx.store.set_document_properties(id, event->document.doc))
                break;
            if (HeldAppChange* held = hold())
            {
                held->properties = true;
                break;
            }
            forward(
                [&](ClientSlot& c)
                {
                    c.conn->send(ipc::properties_message(event->document,
                                                         sid,
                                                         c.window_id,
                                                         ctx.store.revision()));
                });
            break;
        case Kind::Samples:
            if (!ctx.store.store_document_samples(id, event->samples))
                break;
            if (HeldAppChange* held = hold())
            {
                held->series.insert(event->samples.series_index);
                break;
            }
            forward(
                [&](ClientSlot& c)
                { c.conn->send(ipc::samples_message(id, event->samples, sid, c.window_id)); });
            break;
    }
    return HandleResult::Continue;
}

HandleResult handle_req_apply_ops(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg)
{
    const auto sid = ctx.graph.session_id();
    auto       req = ipc::decode_req_apply_ops(msg.payload);
    if (!req)
    {
        send_resp_err(*slot.conn, sid, msg.header.request_id, 400, "REQ_APPLY_OPS does not decode");
        return HandleResult::Continue;
    }
    std::string why;
    if (!ctx.store.accepts_requests(req->figure_id, &why))
    {
        send_resp_err(*slot.conn,
                      sid,
                      msg.header.request_id,
                      ctx.store.has_figure(req->figure_id) ? 403 : 404,
                      why);
        return HandleResult::Continue;
    }
    ctx.store.follow_points(req->figure_id, req->ops);
    if (!ctx.store.apply_ops(req->figure_id, req->ops, &why))
    {
        SPECTRA_LOG_WARN("daemon",
                         "window {}: change to figure {} refused: {}",
                         slot.window_id,
                         req->figure_id,
                         why);
        send_resp_err(*slot.conn, sid, msg.header.request_id, 409, why);
        return HandleResult::Continue;
    }
    for (ipc::SeriesOp& op : req->ops)
        op.was.clear();   // checked: the windows apply it as it is
    ipc::StateOpsPayload out;
    out.figure_id  = req->figure_id;
    out.revision   = ctx.store.revision();
    out.window_id  = slot.window_id;
    out.request_id = msg.header.request_id;
    out.ops        = std::move(req->ops);
    send_state_ops(ctx, out);
    return HandleResult::Continue;
}

}   // namespace spectra::daemon
