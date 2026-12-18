#pragma once

// Phase 2a prototype: a figure document addressed by node IDs, and the
// operations that change its structure (create, remove and move a series).
//
// Not used by the app or the backend yet.  It answers whether operations on
// IDs, ordered by a server, can replace FigureModel and the windows' document
// cache (see history.hpp and sync.hpp for undo and the server's ordering).
//
// The document is a plain value: the figure, grid and axes as one FigureDoc
// buffer, and each series as its own SeriesEntry buffer with its samples.  The
// node IDs sit beside the buffers; the schema and the file format do not
// change in the prototype.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace spectra::doc::ops
{

// A node's ID: never reused for another node.  The top 24 bits name the
// client that made the node (0 = the server or an import), the rest count, so
// a client makes nodes without asking the server first.
using NodeId = uint64_t;

inline constexpr int NODE_COUNTER_BITS = 40;

constexpr NodeId make_node_id(uint32_t client, uint64_t counter)
{
    return (NodeId{client} << NODE_COUNTER_BITS)
           | (counter & ((NodeId{1} << NODE_COUNTER_BITS) - 1));
}
constexpr uint32_t node_client(NodeId id)
{
    return static_cast<uint32_t>(id >> NODE_COUNTER_BITS);
}

// Hands out the IDs of one client: make_node_id(client, 1), (client, 2), ...
class IdSource
{
   public:
    explicit IdSource(uint32_t client = 0) : client_(client) {}
    NodeId   next() { return make_node_id(client_, next_++); }
    uint32_t client() const { return client_; }

   private:
    uint32_t client_;
    uint64_t next_ = 1;
};

struct SeriesNode
{
    NodeId id   = 0;
    NodeId axes = 0;   // the ID of the axes that holds it
    // A finished fb::SeriesEntry buffer (doc::encode<fb::SeriesEntryT>()).
    // Its `axes` field is not used: `axes` above says where the series is.
    std::vector<uint8_t> entry;
    // doc::encode_samples() buffers, in the order they apply (the first
    // replaces, the others append).  Empty for a series without samples.
    std::vector<std::vector<uint8_t>> samples;

    bool operator==(const SeriesNode&) const = default;
};

struct Document
{
    // A finished fb::FigureDoc buffer with the figure, the grid and the axes,
    // and no series.
    std::vector<uint8_t> frame;
    // The IDs of frame's axes, by their position in FigureDoc.axes.
    std::vector<NodeId> axes;
    // Every series, grouped by axes in the order of `axes`, and in draw order
    // within one axes: the order of FigureDoc.series.
    std::vector<SeriesNode> series;

    bool operator==(const Document&) const = default;
};

// The document of FigureDoc buffer @p figure_doc, with series i getting the
// samples buffers samples_by_series[i] (missing entries: no samples).  The
// axes and series get IDs from @p ids, in document order.  nullopt when the
// buffer does not verify, a series names an axes that does not exist, or the
// series are not grouped by axes in axes order.
std::optional<Document> import_document(
    std::span<const uint8_t>                           figure_doc,
    std::span<const std::vector<std::vector<uint8_t>>> samples_by_series,
    IdSource&                                          ids);

// The FigureDoc buffer of @p d (frame plus every series, each entry's `axes`
// set to its axes' position), for doc::apply_document() or a window.
std::vector<uint8_t> export_figure_doc(const Document& d);

// Positions, for tests and the change report.
std::optional<size_t> axes_index(const Document& d, NodeId axes);
std::optional<size_t> series_index(const Document& d, NodeId series);   // in d.series
// The position of @p series among the series of its axes.
std::optional<uint32_t> index_in_axes(const Document& d, NodeId series);

enum class OpKind : uint8_t
{
    CreateSeries,
    RemoveSeries,
    MoveSeries,
};

struct Op
{
    OpKind kind   = OpKind::CreateSeries;
    NodeId series = 0;
    // CreateSeries, MoveSeries: where the series goes, as its position among
    // the series of `axes` once it is there.  A position past the end means
    // the end.
    NodeId   axes  = 0;
    uint32_t index = 0;
    // CreateSeries only: the new series' entry and samples (as SeriesNode).
    std::vector<uint8_t>              entry;
    std::vector<std::vector<uint8_t>> samples;

    bool operator==(const Op&) const = default;
};

Op create_series(NodeId                            series,
                 NodeId                            axes,
                 uint32_t                          index,
                 std::vector<uint8_t>              entry,
                 std::vector<std::vector<uint8_t>> samples = {});
Op remove_series(NodeId series);
Op move_series(NodeId series, NodeId axes, uint32_t index);

// Who made a change.  Only User changes go on a client's undo stack.
enum class Origin : uint8_t
{
    User,     // a person, through a window or the App's UI
    Script,   // Python, Rust, the C++ API
    Stream,   // a live source
};

struct Transaction
{
    uint32_t        client        = 0;   // the client that made it
    uint64_t        id            = 0;   // its number at that client, from 1, rising
    uint64_t        base_revision = 0;   // the document revision it was made on
    Origin          origin        = Origin::User;
    std::string     label;   // "Remove series", for undo menus
    std::vector<Op> ops;

    bool operator==(const Transaction&) const = default;
};

// What one operation changed.  from_* are empty for a create, to_* for a
// removal.
struct Change
{
    OpKind                  kind   = OpKind::CreateSeries;
    NodeId                  series = 0;
    std::optional<NodeId>   from_axes;
    std::optional<uint32_t> from_index;
    std::optional<NodeId>   to_axes;
    std::optional<uint32_t> to_index;

    bool operator==(const Change&) const = default;
};

struct ApplyResult
{
    bool        ok = false;
    std::string error;   // why it was refused, when !ok
    // The operations that undo this transaction, last one first (client, id,
    // origin and label copied from the transaction).  Empty when !ok.
    Transaction         inverse;
    std::vector<Change> changes;   // one per operation, in order
};

// Applies the operations of @p t to @p d in order, all or none: when one is
// invalid, the ones before it are undone and @p d is as it was.
//
// Refused: creating a series whose ID is 0 or already in @p d, in an axes
// that is not in @p d, or with an entry that does not verify as a SeriesEntry
// with a series kind, or samples that do not verify (doc::verify_samples());
// removing or moving a series that is not in @p d; moving to an axes that is
// not in @p d.  A removed series may be created again with its own ID: that
// is how undo restores it.
ApplyResult apply(Document& d, const Transaction& t);

// A rough size of @p t as a message: its entries and samples plus a fixed
// header per operation and transaction.  For the benchmarks only, until the
// operations have a wire format.
size_t estimated_message_size(const Transaction& t);

}   // namespace spectra::doc::ops
