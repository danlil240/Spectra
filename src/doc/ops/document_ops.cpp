// A figure document of node IDs and the operations that change it (see
// document_ops.hpp): importing and exporting the FigureDoc buffer, and
// all-or-none transactions with their inverses.

#include <algorithm>
#include <cstdio>

#include "doc/doc_state.hpp"
#include "doc/ops/document_ops.hpp"

namespace spectra::doc::ops
{

namespace
{

// The position of @p axes in d.axes; only called after axes_index() found it.
size_t axes_position(const Document& d, NodeId axes)
{
    for (size_t i = 0; i < d.axes.size(); ++i)
        if (d.axes[i] == axes)
            return i;
    return d.axes.size();
}

// The global position in d.series where a series goes to (axes, index):
// the start of @p axes' run plus min(index, run length); without a run of its
// own, after every series of axes with a lower position.
size_t insert_position(const Document& d, NodeId axes, uint32_t index)
{
    const size_t pos         = axes_position(d, axes);
    size_t       run_start   = d.series.size();
    size_t       run_end     = d.series.size();
    size_t       first_after = d.series.size();
    bool         has_run     = false;
    for (size_t i = 0; i < d.series.size(); ++i)
    {
        const size_t p = axes_position(d, d.series[i].axes);
        if (p == pos)
        {
            if (!has_run)
            {
                run_start = i;
                has_run   = true;
            }
            run_end = i + 1;
        }
        else if (p > pos && first_after == d.series.size())
        {
            first_after = i;
        }
    }
    if (has_run)
        return run_start + std::min<uint32_t>(index, static_cast<uint32_t>(run_end - run_start));
    return first_after;
}

void place_node(Document& d, SeriesNode node, NodeId axes, uint32_t index)
{
    node.axes      = axes;
    const auto pos = insert_position(d, axes, index);
    d.series.insert(d.series.begin() + static_cast<ptrdiff_t>(pos), std::move(node));
}

void insert_node(Document& d, const Op& op)
{
    SeriesNode node;
    node.id      = op.series;
    node.entry   = op.entry;
    node.samples = op.samples;
    place_node(d, std::move(node), op.axes, op.index);
}

// Moves series @p id (which is in @p d) to (@p axes, @p index), keeping its
// entry and samples.
void move_node(Document& d, NodeId id, NodeId axes, uint32_t index)
{
    const auto it   = std::find_if(d.series.begin(),
                                 d.series.end(),
                                 [id](const SeriesNode& n) { return n.id == id; });
    SeriesNode node = std::move(*it);
    d.series.erase(it);
    place_node(d, std::move(node), axes, index);
}

void erase_node(Document& d, NodeId id)
{
    const auto it = std::find_if(d.series.begin(),
                                 d.series.end(),
                                 [id](const SeriesNode& n) { return n.id == id; });
    if (it != d.series.end())
        d.series.erase(it);
}

std::string fmt_err(size_t op_no, NodeId id, const char* what)
{
    char buf[128];
    std::snprintf(buf,
                  sizeof(buf),
                  "op %zu: series 0x%llx %s",
                  op_no,
                  static_cast<unsigned long long>(id),
                  what);
    return std::string(buf);
}

std::string fmt_err_axes(size_t op_no, NodeId id)
{
    char buf[128];
    std::snprintf(buf,
                  sizeof(buf),
                  "op %zu: axes 0x%llx not in document",
                  op_no,
                  static_cast<unsigned long long>(id));
    return std::string(buf);
}

// One operation of apply(): validates, mutates @p d, fills @p change and
// pushes the inverse op onto @p inverse.  False with @p error when invalid.
bool op_create(Document&        d,
               const Op&        op,
               size_t           op_no,
               std::string&     error,
               Change&          change,
               std::vector<Op>& inverse)
{
    if (op.series == 0)
    {
        error = fmt_err(op_no, op.series, "id must not be 0");
        return false;
    }
    if (series_index(d, op.series))
    {
        error = fmt_err(op_no, op.series, "already exists");
        return false;
    }
    if (!axes_index(d, op.axes))
    {
        error = fmt_err_axes(op_no, op.axes);
        return false;
    }
    const auto entry = doc::decode<fb::SeriesEntryT>(op.entry);
    if (!entry || entry->kind.type == fb::SeriesKind::NONE)
    {
        error = fmt_err(op_no, op.series, "entry does not decode as a SeriesEntry with a kind");
        return false;
    }
    for (const auto& s : op.samples)
    {
        if (!doc::verify_samples(s))
        {
            error = fmt_err(op_no, op.series, "samples do not verify");
            return false;
        }
    }
    insert_node(d, op);
    change.kind     = OpKind::CreateSeries;
    change.series   = op.series;
    change.to_axes  = op.axes;
    change.to_index = index_in_axes(d, op.series);
    inverse.push_back(remove_series(op.series));
    return true;
}

bool op_remove(Document&        d,
               const Op&        op,
               size_t           op_no,
               std::string&     error,
               Change&          change,
               std::vector<Op>& inverse)
{
    const auto i = series_index(d, op.series);
    if (!i)
    {
        error = fmt_err(op_no, op.series, "not found");
        return false;
    }
    const SeriesNode& node = d.series[*i];
    change.kind            = OpKind::RemoveSeries;
    change.series          = op.series;
    change.from_axes       = node.axes;
    change.from_index      = index_in_axes(d, op.series);
    inverse.push_back(
        create_series(op.series, node.axes, *change.from_index, node.entry, node.samples));
    erase_node(d, op.series);
    return true;
}

bool op_move(Document&        d,
             const Op&        op,
             size_t           op_no,
             std::string&     error,
             Change&          change,
             std::vector<Op>& inverse)
{
    if (!series_index(d, op.series))
    {
        error = fmt_err(op_no, op.series, "not found");
        return false;
    }
    if (!axes_index(d, op.axes))
    {
        error = fmt_err_axes(op_no, op.axes);
        return false;
    }
    change.kind       = OpKind::MoveSeries;
    change.series     = op.series;
    change.from_axes  = d.series[*series_index(d, op.series)].axes;
    change.from_index = index_in_axes(d, op.series);
    move_node(d, op.series, op.axes, op.index);
    change.to_axes  = op.axes;
    change.to_index = index_in_axes(d, op.series);
    inverse.push_back(move_series(op.series, *change.from_axes, *change.from_index));
    return true;
}

// Applies an inverse op (as gathered by op_create/op_remove/op_move); it is
// valid by construction and cannot fail.
void undo_op(Document& d, const Op& inv)
{
    switch (inv.kind)
    {
        case OpKind::CreateSeries:
            insert_node(d, inv);
            break;
        case OpKind::RemoveSeries:
            erase_node(d, inv.series);
            break;
        case OpKind::MoveSeries:
            move_node(d, inv.series, inv.axes, inv.index);
            break;
    }
}

}   // namespace

std::optional<size_t> axes_index(const Document& d, NodeId axes)
{
    for (size_t i = 0; i < d.axes.size(); ++i)
        if (d.axes[i] == axes)
            return i;
    return std::nullopt;
}

std::optional<size_t> series_index(const Document& d, NodeId series)
{
    for (size_t i = 0; i < d.series.size(); ++i)
        if (d.series[i].id == series)
            return i;
    return std::nullopt;
}

std::optional<uint32_t> index_in_axes(const Document& d, NodeId series)
{
    const auto s = series_index(d, series);
    if (!s)
        return std::nullopt;
    uint32_t k = 0;
    for (size_t i = 0; i < *s; ++i)
        if (d.series[i].axes == d.series[*s].axes)
            ++k;
    return k;
}

std::optional<Document> import_document(
    std::span<const uint8_t>                           figure_doc,
    std::span<const std::vector<std::vector<uint8_t>>> samples_by_series,
    IdSource&                                          ids)
{
    auto decoded = doc::decode<fb::FigureDocT>(figure_doc);
    if (!decoded)
        return std::nullopt;
    fb::FigureDocT fig = std::move(*decoded);

    const size_t n_axes = fig.axes.size();
    for (size_t i = 0; i < fig.series.size(); ++i)
    {
        const auto& s = fig.series[i];
        if (!s || s->axes >= n_axes || (i > 0 && s->axes < fig.series[i - 1]->axes))
            return std::nullopt;
    }

    Document d;
    d.axes.reserve(n_axes);
    for (size_t i = 0; i < n_axes; ++i)
        d.axes.push_back(ids.next());

    for (size_t i = 0; i < fig.series.size(); ++i)
    {
        SeriesNode node;
        node.id                = ids.next();
        node.axes              = d.axes[fig.series[i]->axes];
        fb::SeriesEntryT entry = std::move(*fig.series[i]);
        entry.axes             = 0;   // node.axes says where it is
        node.entry             = doc::encode(entry);
        if (i < samples_by_series.size())
            node.samples = samples_by_series[i];
        d.series.push_back(std::move(node));
    }

    fig.series.clear();
    d.frame = doc::encode(fig);
    return d;
}

std::vector<uint8_t> export_figure_doc(const Document& d)
{
    auto fig = doc::decode<fb::FigureDocT>(d.frame);
    if (!fig)
        return {};
    for (const auto& node : d.series)
    {
        const auto pos = axes_index(d, node.axes);
        if (!pos)
            continue;
        auto entry = doc::decode<fb::SeriesEntryT>(node.entry);
        if (!entry)
            continue;
        entry->axes = static_cast<uint32_t>(*pos);
        fig->series.push_back(std::make_unique<fb::SeriesEntryT>(std::move(*entry)));
    }
    return doc::encode(*fig);
}

Op create_series(NodeId                            series,
                 NodeId                            axes,
                 uint32_t                          index,
                 std::vector<uint8_t>              entry,
                 std::vector<std::vector<uint8_t>> samples)
{
    Op op;
    op.kind    = OpKind::CreateSeries;
    op.series  = series;
    op.axes    = axes;
    op.index   = index;
    op.entry   = std::move(entry);
    op.samples = std::move(samples);
    return op;
}

Op remove_series(NodeId series)
{
    Op op;
    op.kind   = OpKind::RemoveSeries;
    op.series = series;
    return op;
}

Op move_series(NodeId series, NodeId axes, uint32_t index)
{
    Op op;
    op.kind   = OpKind::MoveSeries;
    op.series = series;
    op.axes   = axes;
    op.index  = index;
    return op;
}

ApplyResult apply(Document& d, const Transaction& t)
{
    ApplyResult     res;
    std::vector<Op> inverse;
    for (size_t i = 0; i < t.ops.size(); ++i)
    {
        Change      change;
        std::string error;
        bool        ok = false;
        switch (t.ops[i].kind)
        {
            case OpKind::CreateSeries:
                ok = op_create(d, t.ops[i], i, error, change, inverse);
                break;
            case OpKind::RemoveSeries:
                ok = op_remove(d, t.ops[i], i, error, change, inverse);
                break;
            case OpKind::MoveSeries:
                ok = op_move(d, t.ops[i], i, error, change, inverse);
                break;
        }
        if (!ok)
        {
            for (auto it = inverse.rbegin(); it != inverse.rend(); ++it)
                undo_op(d, *it);
            res.ok    = false;
            res.error = std::move(error);
            res.changes.clear();
            return res;
        }
        res.changes.push_back(std::move(change));
    }
    res.ok                    = true;
    res.inverse.client        = t.client;
    res.inverse.id            = t.id;
    res.inverse.base_revision = t.base_revision;
    res.inverse.origin        = t.origin;
    res.inverse.label         = t.label;
    res.inverse.ops.assign(inverse.rbegin(), inverse.rend());
    return res;
}

size_t estimated_message_size(const Transaction& t)
{
    size_t size = 32 + t.label.size();
    for (const auto& op : t.ops)
    {
        size += 24 + op.entry.size();
        for (const auto& s : op.samples)
            size += s.size();
    }
    return size;
}

}   // namespace spectra::doc::ops