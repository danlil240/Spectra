#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "daemon_server.hpp"

namespace spectra::daemon
{

// Reassembles chunked REQ_SET_SAMPLES transfers: the bytes of one SeriesData
// buffer.  Pure logic, no I/O.  Chunks for one (client, figure, series) must
// arrive in order starting at chunk_index 0; a chunk_index 0 restarts the
// assembly.  Memory is bounded per assembly and across all pending ones.
class SamplesChunkAssembler
{
   public:
    enum class Status
    {
        Complete,   // `bytes` holds the whole buffer: apply it.
        Pending,    // chunk buffered, more expected: reply OK.
        Error,      // `error` describes the problem; pending state was dropped.
    };

    struct Result
    {
        Status               status = Status::Error;
        std::vector<uint8_t> bytes;
        std::string          error;
    };

    // Default limits: 1 GiB per assembly, 2 GiB pending in total.
    static constexpr uint64_t DEFAULT_MAX_BYTES_PER_ASSEMBLY = uint64_t{1} << 30;
    static constexpr uint64_t DEFAULT_MAX_PENDING_BYTES      = uint64_t{2} << 30;

    SamplesChunkAssembler() = default;
    SamplesChunkAssembler(uint64_t max_bytes_per_assembly, uint64_t max_pending_bytes)
        : max_bytes_per_assembly_(max_bytes_per_assembly), max_pending_bytes_(max_pending_bytes)
    {
    }

    // Feed one decoded REQ_SET_SAMPLES; `req.samples` is consumed.  An
    // unchunked request completes at once and drops a half-built assembly
    // for the same key.
    Result add(uint64_t client_id, ipc::ReqSetSamplesPayload&& req);

    // Drop every pending assembly that belongs to `client_id`.
    void drop_client(uint64_t client_id);

    // Drop pending assemblies whose client id is not in `live_client_ids`.
    void retain_clients(const std::vector<uint64_t>& live_client_ids);

    size_t   pending_count() const { return pending_.size(); }
    uint64_t pending_bytes() const { return pending_bytes_; }

   private:
    using Key = std::tuple<uint64_t, uint64_t, uint32_t>;   // client, figure, series

    struct Pending
    {
        uint32_t             chunk_count = 0;
        uint32_t             next_index  = 0;
        uint64_t             total_size  = 0;
        std::vector<uint8_t> bytes;
    };

    void   erase(std::map<Key, Pending>::iterator it);
    Result fail(const Key& key, std::string message);

    uint64_t               max_bytes_per_assembly_ = DEFAULT_MAX_BYTES_PER_ASSEMBLY;
    uint64_t               max_pending_bytes_      = DEFAULT_MAX_PENDING_BYTES;
    uint64_t               pending_bytes_          = 0;   // sum of reserved total_size
    std::map<Key, Pending> pending_;
};

// Handles Python client requests (REQ_CREATE_FIGURE, REQ_ADD_SERIES, REQ_SET_SAMPLES,
// REQ_SET_PROPERTIES, REQ_SHOW, REQ_APPEND_DATA, REQ_REMOVE_SERIES, REQ_CLOSE_FIGURE,
// REQ_DESTROY_FIGURE, REQ_LIST_FIGURES, REQ_RECONNECT, REQ_DISCONNECT,
// REQ_GET_SNAPSHOT, REQ_CREATE_AXES, REQ_EXPORT_FIGURE, ...).

// Runs the handler of a client's figure request; nullopt when msg is of
// another type (a window's or an app's message, a topic).
std::optional<HandleResult> handle_client_request(DaemonContext&      ctx,
                                                  ClientSlot&         slot,
                                                  const ipc::Message& msg);

// ─── SamplesChunkAssembler (inline: header-only so unit tests can use it) ───

inline void SamplesChunkAssembler::erase(std::map<Key, Pending>::iterator it)
{
    pending_bytes_ -= std::min(pending_bytes_, it->second.total_size);
    pending_.erase(it);
}

inline SamplesChunkAssembler::Result SamplesChunkAssembler::fail(const Key&  key,
                                                                 std::string message)
{
    auto it = pending_.find(key);
    if (it != pending_.end())
        erase(it);
    Result r;
    r.status = Status::Error;
    r.error  = std::move(message);
    return r;
}

inline SamplesChunkAssembler::Result SamplesChunkAssembler::add(uint64_t client_id,
                                                                ipc::ReqSetSamplesPayload&& req)
{
    const Key key{client_id, req.figure_id, req.series_index};

    if (!req.is_chunked())
    {
        if (req.chunk_index != 0)
            return fail(key, "Invalid chunk index for unchunked samples");
        // A complete buffer supersedes any half-built chunked transfer.
        auto it = pending_.find(key);
        if (it != pending_.end())
            erase(it);
        Result r;
        r.status = Status::Complete;
        r.bytes  = std::move(req.samples);
        return r;
    }

    if (req.chunk_index >= req.chunk_count)
        return fail(key, "Chunk index out of range");

    auto it = pending_.find(key);
    if (req.chunk_index == 0)
    {
        // chunk 0 (re)starts the transfer.
        if (it != pending_.end())
            erase(it);
        if (req.total_size == 0)
            return fail(key, "Chunked samples with zero total_size");
        if (req.total_size > max_bytes_per_assembly_)
            return fail(key, "Chunked samples exceed the maximum size");
        if (pending_bytes_ + req.total_size > max_pending_bytes_)
            return fail(key, "Too many chunked samples pending");

        Pending p;
        p.chunk_count = req.chunk_count;
        p.total_size  = req.total_size;
        p.bytes.reserve(static_cast<size_t>(req.total_size));
        it = pending_.emplace(key, std::move(p)).first;
        pending_bytes_ += req.total_size;
    }
    else
    {
        if (it == pending_.end())
            return fail(key, "Chunk received without chunk 0");
        const Pending& p = it->second;
        if (req.chunk_count != p.chunk_count || req.total_size != p.total_size)
            return fail(key, "Chunk metadata does not match transfer");
        if (req.chunk_index != p.next_index)
            return fail(key, "Out-of-order chunk");
    }

    Pending& p = it->second;
    if (req.samples.size() > p.total_size - p.bytes.size())
        return fail(key, "Chunked samples exceed the declared total_size");
    p.bytes.insert(p.bytes.end(), req.samples.begin(), req.samples.end());
    ++p.next_index;

    if (p.next_index < p.chunk_count)
    {
        Result r;
        r.status = Status::Pending;
        return r;
    }

    if (p.bytes.size() != p.total_size)
        return fail(key, "Chunked samples shorter than the declared total_size");

    Result r;
    r.status = Status::Complete;
    r.bytes  = std::move(p.bytes);
    erase(it);
    return r;
}

inline void SamplesChunkAssembler::drop_client(uint64_t client_id)
{
    for (auto it = pending_.begin(); it != pending_.end();)
    {
        auto next = std::next(it);
        if (std::get<0>(it->first) == client_id)
            erase(it);
        it = next;
    }
}

inline void SamplesChunkAssembler::retain_clients(const std::vector<uint64_t>& live_client_ids)
{
    for (auto it = pending_.begin(); it != pending_.end();)
    {
        auto       next = std::next(it);
        const auto id   = std::get<0>(it->first);
        if (std::find(live_client_ids.begin(), live_client_ids.end(), id) == live_client_ids.end())
            erase(it);
        it = next;
    }
}

HandleResult handle_req_create_figure(DaemonContext&      ctx,
                                      ClientSlot&         slot,
                                      const ipc::Message& msg);

HandleResult handle_req_create_axes(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_add_series(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

// REQ_SET_SAMPLES: a series' samples as a SeriesData buffer, maybe chunked
// (ipc::ReqSetSamplesPayload).  RESP_OK for every message; RESP_ERR 400 for
// a bad payload or samples of another type, 403 for an app's figure, 404
// for an unknown figure or series.
HandleResult handle_req_set_samples(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_show(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_append_data(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_remove_series(DaemonContext&      ctx,
                                      ClientSlot&         slot,
                                      const ipc::Message& msg);

HandleResult handle_req_close_figure(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_set_properties(DaemonContext&      ctx,
                                       ClientSlot&         slot,
                                       const ipc::Message& msg);

// Changes that are not a property of the document (samples beside it, a
// style sheet over everything, annotations added or removed, knobs).
HandleResult handle_req_set_color_values(DaemonContext&      ctx,
                                         ClientSlot&         slot,
                                         const ipc::Message& msg);
HandleResult handle_req_apply_style(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
HandleResult handle_req_add_annotation(DaemonContext&      ctx,
                                       ClientSlot&         slot,
                                       const ipc::Message& msg);
HandleResult handle_req_clear_annotations(DaemonContext&      ctx,
                                          ClientSlot&         slot,
                                          const ipc::Message& msg);
HandleResult handle_req_add_knob(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_destroy_figure(DaemonContext&      ctx,
                                       ClientSlot&         slot,
                                       const ipc::Message& msg);

HandleResult handle_req_list_figures(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_reconnect(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_disconnect(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_get_snapshot(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

// One figure's document (ipc::ReqGetDocumentPayload): RESP_DOCUMENT, or
// RESP_ERR 400 / 404 / 413.
HandleResult handle_req_get_document(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

HandleResult handle_req_anim_start(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
// Turn continuous redraw back off; replies RESP_OK (404 for an unknown figure).
HandleResult handle_req_anim_stop(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

// Render a figure offscreen to a PNG/SVG file (figure_export.hpp); replies once written.
HandleResult handle_req_export_figure(DaemonContext&      ctx,
                                      ClientSlot&         slot,
                                      const ipc::Message& msg);

}   // namespace spectra::daemon
