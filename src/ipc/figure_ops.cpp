// Structure changes by node ID (see figure_ops.hpp).

#include "ipc/figure_ops.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <unordered_map>
#include <utility>

#include "doc/doc_state.hpp"

namespace spectra::ipc
{

namespace
{

// Fails the call: @p why to *error (the caller logs what it refuses).
bool fail(std::string* error, std::string why)
{
    SPECTRA_LOG_DEBUG("ipc", "apply_ops: {}", why);
    if (error)
        *error = std::move(why);
    return false;
}

// The figure's axes in document order: by grid cell, a cell's 3D axes, then
// its 2D axes followed by its twin (as capture_document() lists them).
template <class FigureT>
std::vector<AxesBase*> figure_axes(FigureT& figure)
{
    std::vector<AxesBase*> out;
    const size_t           cells = std::max(figure.axes().size(), figure.all_axes().size());
    for (size_t i = 0; i < cells; ++i)
    {
        if (i < figure.all_axes().size() && figure.all_axes()[i])
            out.push_back(figure.all_axes()[i].get());
        if (i < figure.axes().size() && figure.axes()[i])
        {
            out.push_back(figure.axes()[i].get());
            if (Axes* twin = figure.axes()[i]->twin())
                out.push_back(twin);
        }
    }
    return out;
}

// Where series @p id is, or nothing (0 never matches).
struct SeriesWhere
{
    AxesBase* axes  = nullptr;
    size_t    index = 0;
};

std::optional<SeriesWhere> find_series(Figure& figure, uint64_t id)
{
    if (id == 0)
        return std::nullopt;
    for (AxesBase* axes : figure_axes(figure))
    {
        const auto& series = axes->series();
        for (size_t i = 0; i < series.size(); ++i)
            if (series[i] && series[i]->node_id() == id)
                return SeriesWhere{axes, i};
    }
    return std::nullopt;
}

// The axes with node ID @p id, or null (0 never matches).
AxesBase* find_axes(Figure& figure, uint64_t id)
{
    if (id == 0)
        return nullptr;
    for (AxesBase* axes : figure_axes(figure))
        if (axes->node_id() == id)
            return axes;
    return nullptr;
}

// The series node IDs of @p figure (0 is never one).
std::set<uint64_t> series_ids(Figure& figure)
{
    std::set<uint64_t> ids;
    for (AxesBase* axes : figure_axes(figure))
        for (const auto& s : axes->series())
            if (s && s->node_id() != 0)
                ids.insert(s->node_id());
    return ids;
}

// Checks a Create against the series IDs @p present (the figure's, or the
// figure's after the ops before it): false with the reason in *why.
bool check_create(Figure&                   figure,
                  const SeriesOp&           op,
                  const std::set<uint64_t>& present,
                  std::string*              why)
{
    if (op.series == 0 || present.count(op.series) != 0)
    {
        *why = "ID " + std::to_string(op.series) + " is taken";
        return false;
    }
    for (AxesBase* axes : figure_axes(figure))
        if (axes->node_id() == op.series)
        {
            *why = "ID " + std::to_string(op.series) + " is taken";
            return false;
        }
    if (!find_axes(figure, op.axes))
    {
        *why = "no axes has ID " + std::to_string(op.axes);
        return false;
    }
    const auto entry = doc::decode<doc::fb::SeriesEntryT>(op.entry);
    if (!entry)
    {
        *why = "the entry does not verify";
        return false;
    }
    if (!doc::new_document_series(*entry))
    {
        *why = "a series kind this build does not know";
        return false;
    }
    for (size_t k = 0; k < op.samples.size(); ++k)
        if (!doc::verify_samples(op.samples[k]))
        {
            *why = "samples " + std::to_string(k) + " do not verify";
            return false;
        }
    return true;
}

// Applies a Create (checked before): the series gets its node ID, its
// properties, its samples and its properties again, at its place among its
// axes' series.  False with the reason in *why; the series is removed again.
bool apply_create(Figure& figure, const SeriesOp& op, std::string* why)
{
    const auto entry = doc::decode<doc::fb::SeriesEntryT>(op.entry);
    AxesBase*  axes  = find_axes(figure, op.axes);
    if (!entry || !axes)
        return false;   // checked before
    auto u = doc::new_document_series(*entry);
    if (!u)
        return false;   // checked before
    Series& s = axes->adopt_series(std::move(u));
    s.set_node_id(op.series);
    doc::apply_series_entry(*entry, s);
    for (size_t k = 0; k < op.samples.size(); ++k)
    {
        if (doc::apply_samples(op.samples[k], s))
            continue;
        if (const auto where = find_series(figure, op.series))
            where->axes->remove_series(where->index);
        *why = "samples " + std::to_string(k) + " do not apply";
        return false;
    }
    doc::apply_series_entry(*entry, s);
    const size_t size = axes->series().size();
    const size_t to   = std::min<size_t>(op.index, size - 1);
    if (size - 1 != to)
        axes->move_series(size - 1, to);
    return true;
}

// Applies a Move (checked before): within its axes the series changes place;
// to another axes it is captured as a Create (its entry and samples), removed
// and created there.  False with the reason in *why.
bool apply_move(Figure& figure, const SeriesOp& op, std::string* why)
{
    const auto where  = find_series(figure, op.series);
    AxesBase*  target = find_axes(figure, op.axes);
    if (!where)
    {
        *why = "no series has ID " + std::to_string(op.series);
        return false;
    }
    if (!target)
    {
        *why = "no axes has ID " + std::to_string(op.axes);
        return false;
    }
    if (where->axes == target)
    {
        const size_t size = target->series().size();
        const size_t to   = std::min<size_t>(op.index, size - 1);
        if (to != where->index)
            target->move_series(where->index, to);
        return true;
    }
    const Series& series = *where->axes->series()[where->index];
    SeriesOp      created;
    created.kind    = SeriesOp::Kind::Create;
    created.series  = op.series;
    created.axes    = op.axes;
    created.index   = op.index;
    created.entry   = doc::encode(doc::capture_series_entry(series));
    created.samples = doc::encode_samples(series);
    // Refuse before removing what could not be created again.
    const auto entry = doc::decode<doc::fb::SeriesEntryT>(created.entry);
    if (!entry || !doc::new_document_series(*entry))
    {
        *why = "a series kind this build does not know";
        return false;
    }
    where->axes->remove_series(where->index);
    return apply_create(figure, created, why);
}

// The index in FigureDoc.series of the series with ID @p id (0 never matches).
std::optional<size_t> doc_series_index(const doc::fb::FigureDocT& value, uint64_t id)
{
    if (id == 0)
        return std::nullopt;
    for (size_t i = 0; i < value.series.size(); ++i)
        if (value.series[i] && value.series[i]->id == id)
            return i;
    return std::nullopt;
}

// The index in FigureDoc.axes of the axes with ID @p id (0 never matches).
std::optional<size_t> doc_axes_index(const doc::fb::FigureDocT& value, uint64_t id)
{
    if (id == 0)
        return std::nullopt;
    for (size_t i = 0; i < value.axes.size(); ++i)
        if (value.axes[i] && value.axes[i]->id == id)
            return i;
    return std::nullopt;
}

// Where in FigureDoc.series a series goes to be place @p index among the
// series of axes @p a: before its series @p index, after its last one, or,
// when it has none, before the first series of a later axes.
size_t doc_series_place(const doc::fb::FigureDocT& value, size_t a, size_t index)
{
    std::vector<size_t> places;
    for (size_t i = 0; i < value.series.size(); ++i)
        if (value.series[i] && value.series[i]->axes == a)
            places.push_back(i);
    if (index < places.size())
        return places[index];
    if (!places.empty())
        return places.back() + 1;
    for (size_t i = 0; i < value.series.size(); ++i)
        if (value.series[i] && value.series[i]->axes > a)
            return i;
    return value.series.size();
}

// Checks a Set's property IDs against table S's and its state against S:
// false with the reason in *why when an ID is not the table's or the state
// does not verify.
template <class S>
bool check_props(const SeriesOp& op, std::string* why)
{
    for (const uint16_t id : op.props)
        if (std::none_of(doc::StateTraits<S>::props.begin(),
                         doc::StateTraits<S>::props.end(),
                         [id](const doc::PropInfo& p) { return p.id == id; }))
        {
            *why = "unknown property " + std::to_string(id);
            return false;
        }
    if (!doc::decode<S>(op.state))
    {
        *why = "the state does not verify";
        return false;
    }
    return true;
}

// Checks a Set against the figure the ops before it leave: the node is there
// (a series an earlier Create of the batch makes it too), op.props are IDs of
// the node's table and op.state decodes as that table.  False with the reason
// in *why.
bool check_set(Figure&                   figure,
               std::span<const SeriesOp> ops,
               const SeriesOp&           op,
               const std::set<uint64_t>& present,
               std::string*              why)
{
    switch (static_cast<PropertyNode>(op.node))
    {
        case PropertyNode::Figure:
            return check_props<doc::fb::FigureStateT>(op, why);
        case PropertyNode::Axes:
        {
            AxesBase* axes = find_axes(figure, op.axes);
            if (!axes)
            {
                *why = "no axes has ID " + std::to_string(op.axes);
                return false;
            }
            if (dynamic_cast<Axes*>(axes))
                return check_props<doc::fb::AxesStateT>(op, why);
            return check_props<doc::fb::Axes3DStateT>(op, why);
        }
        case PropertyNode::Annotation:
        {
            AxesBase* axes = find_axes(figure, op.axes);
            if (!axes)
            {
                *why = "no axes has ID " + std::to_string(op.axes);
                return false;
            }
            auto* a2 = dynamic_cast<Axes*>(axes);
            if (!a2)
            {
                *why = "the axes is 3D";
                return false;
            }
            if (op.annotation >= a2->annotations().size())
            {
                *why = "annotation " + std::to_string(op.annotation) + " is out of range";
                return false;
            }
            return check_props<doc::fb::AnnotationStateT>(op, why);
        }
        case PropertyNode::Series:
            if (present.count(op.series) == 0)
            {
                *why = "no series has ID " + std::to_string(op.series);
                return false;
            }
            return check_props<doc::fb::SeriesStateT>(op, why);
        case PropertyNode::SeriesKind:
        {
            if (present.count(op.series) == 0)
            {
                *why = "no series has ID " + std::to_string(op.series);
                return false;
            }
            // The kind's table: from the entry of the last Create of the
            // series before this op in the batch (a Remove, Create pair can
            // change its kind), else from the series in the figure.  @p op
            // is one of @p ops.
            const SeriesOp* created = nullptr;
            for (const SeriesOp* c = ops.data(); c < &op; ++c)
                if (c->series == op.series && c->kind == SeriesOp::Kind::Create)
                    created = c;
            if (created)
            {
                const auto entry = doc::decode<doc::fb::SeriesEntryT>(created->entry);
                if (entry)
                {
#define SPECTRA_IPC_ENTRY_KIND(State, Class) \
    if (entry->kind.As##State())             \
        return check_props<doc::fb::State##T>(op, why);
                    SPECTRA_DOC_SERIES_KIND(SPECTRA_IPC_ENTRY_KIND)
#undef SPECTRA_IPC_ENTRY_KIND
                }
            }
            else if (const auto where = find_series(figure, op.series))
            {
                const auto kind = doc::capture_kind(*where->axes->series()[where->index]);
#define SPECTRA_IPC_KIND(State, Class) \
    if (kind.As##State())              \
        return check_props<doc::fb::State##T>(op, why);
                SPECTRA_DOC_SERIES_KIND(SPECTRA_IPC_KIND)
#undef SPECTRA_IPC_KIND
            }
            *why = "the series has no kind";
            return false;
        }
        default:
            *why = "unknown node " + std::to_string(op.node);
            return false;
    }
}

// Applies a Set: the node's properties take their values from op.state (the
// IDs and the state checked again by doc::set_properties() and
// set_kind_properties()).  False with the reason in *why when the node is not
// in the figure or the properties do not apply.
bool apply_set(Figure& figure, const SeriesOp& op, std::string* why)
{
    bool ok = false;
    switch (static_cast<PropertyNode>(op.node))
    {
        case PropertyNode::Figure:
            ok = doc::set_properties(figure, op.props, op.state);
            break;
        case PropertyNode::Series:
        case PropertyNode::SeriesKind:
        {
            const auto where = find_series(figure, op.series);
            if (!where)
            {
                *why = "no series has ID " + std::to_string(op.series);
                return false;
            }
            Series& s = *where->axes->series()[where->index];
            ok        = op.node == static_cast<uint8_t>(PropertyNode::Series)
                            ? doc::set_properties(s, op.props, op.state)
                            : doc::set_kind_properties(s, op.props, op.state);
            break;
        }
        case PropertyNode::Axes:
        case PropertyNode::Annotation:
        {
            AxesBase* axes = find_axes(figure, op.axes);
            if (!axes)
            {
                *why = "no axes has ID " + std::to_string(op.axes);
                return false;
            }
            if (static_cast<PropertyNode>(op.node) == PropertyNode::Annotation)
            {
                auto* a2 = dynamic_cast<Axes*>(axes);
                if (!a2)
                {
                    *why = "the axes is 3D";
                    return false;
                }
                if (op.annotation < a2->annotations().size())
                    ok = doc::set_properties(*a2->annotations()[op.annotation], op.props, op.state);
                else
                    *why = "annotation " + std::to_string(op.annotation) + " is out of range";
            }
            else if (auto* a2 = dynamic_cast<Axes*>(axes))
                ok = doc::set_properties(*a2, op.props, op.state);
            else if (auto* a3 = dynamic_cast<Axes3D*>(axes))
                ok = doc::set_properties(*a3, op.props, op.state);
            else
                *why = "the axes is neither 2D nor 3D";
            break;
        }
        default:
            *why = "unknown node " + std::to_string(op.node);
            return false;
    }
    if (!ok && why->empty())
        *why = "the properties do not apply";
    return ok;
}

// Gives table S's @p dst the properties @p op.props from @p op.state: every
// ID checked against the table's, the state decoded, then the listed
// properties copied from it.  False with the reason in *error, @p dst
// unchanged.
template <class S>
bool doc_set_props(S& dst, const SeriesOp& op, std::string* error)
{
    using Prop = typename doc::StateTraits<S>::Prop;
    std::vector<Prop> props;
    props.reserve(op.props.size());
    for (const uint16_t id : op.props)
    {
        if (std::none_of(doc::StateTraits<S>::props.begin(),
                         doc::StateTraits<S>::props.end(),
                         [id](const doc::PropInfo& p) { return p.id == id; }))
            return fail(error, "unknown property " + std::to_string(id));
        props.push_back(static_cast<Prop>(id));
    }
    const auto src = doc::decode<S>(op.state);
    if (!src)
        return fail(error, "the state does not verify");
    doc::copy_props(dst, *src, props);
    return true;
}

// The table S with @p op.props' values from @p op.state and the rest from
// @p current, for a table a union holds (no writable pointer into it).  As
// doc_set_props(), as a value; nothing with the reason in *error.
template <class S>
std::optional<S> doc_merge(const S& current, const SeriesOp& op, std::string* error)
{
    using Prop        = typename doc::StateTraits<S>::Prop;
    const auto& table = doc::StateTraits<S>::props;
    for (const uint16_t id : op.props)
        if (std::none_of(table.begin(),
                         table.end(),
                         [id](const doc::PropInfo& p) { return p.id == id; }))
        {
            fail(error, "unknown property " + std::to_string(id));
            return std::nullopt;
        }
    const auto src = doc::decode<S>(op.state);
    if (!src)
    {
        fail(error, "the state does not verify");
        return std::nullopt;
    }
    std::vector<Prop> rest;
    for (const auto& info : table)
        if (std::find(op.props.begin(), op.props.end(), info.id) == op.props.end())
            rest.push_back(static_cast<Prop>(info.id));
    S merged = std::move(*src);
    doc::copy_props(merged, current, rest);
    return merged;
}

// Appends to @p out the Set op that brings the node's table from its base
// value @p base to its live one @p live: the PROP_SAVE properties that differ
// (@p drop refuses more), as @p live encoded.  The node's ID goes in both ID
// fields (Set reads the one its node names).  Nothing when @p base is null or
// no property differs.
template <class S, class Drop>
void diff_set_op(std::vector<SeriesOp>& out,
                 PropertyNode           node,
                 uint64_t               id,
                 uint32_t               annotation,
                 const S*               base,
                 const S&               live,
                 Drop                   drop)
{
    if (!base)
        return;
    const auto            changed = doc::diff(*base, live);
    std::vector<uint16_t> props;
    for (const auto& info : doc::StateTraits<S>::props)
    {
        const auto prop = static_cast<typename doc::StateTraits<S>::Prop>(info.id);
        if ((info.flags & doc::PROP_SAVE) != 0 && !drop(prop)
            && std::find(changed.begin(), changed.end(), prop) != changed.end())
            props.push_back(info.id);
    }
    if (props.empty())
        return;
    SeriesOp op;
    op.kind       = SeriesOp::Kind::Set;
    op.node       = static_cast<uint8_t>(node);
    op.series     = id;
    op.axes       = id;
    op.annotation = annotation;
    op.props      = std::move(props);
    op.state      = doc::encode(live);
    out.push_back(std::move(op));
}

}   // namespace

bool apply_ops(std::vector<uint8_t>&       doc,
               std::vector<FigureSamples>* samples,
               std::span<const SeriesOp>   ops,
               std::string*                error)
{
    auto value = doc::decode<doc::fb::FigureDocT>(doc);
    if (!value)
        return fail(error, "the document does not verify");
    std::vector<FigureSamples> kept = samples ? *samples : std::vector<FigureSamples>{};
    for (const SeriesOp& op : ops)
    {
        if (op.kind == SeriesOp::Kind::Remove)
        {
            const auto found = doc_series_index(*value, op.series);
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
            const size_t index = *found;
            value->series.erase(value->series.begin() + static_cast<std::ptrdiff_t>(index));
            kept.erase(
                std::remove_if(kept.begin(),
                               kept.end(),
                               [index](const FigureSamples& s) { return s.series_index == index; }),
                kept.end());
            for (auto& s : kept)
                if (s.series_index > index)
                    --s.series_index;
            continue;
        }
        if (op.kind == SeriesOp::Kind::Move)
        {
            // Out at its place with its samples, in at its new place.
            const auto found = doc_series_index(*value, op.series);
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
            const auto target = doc_axes_index(*value, op.axes);
            if (!target)
                return fail(error, "no axes has ID " + std::to_string(op.axes));
            const size_t index = *found;
            const size_t a     = *target;
            auto         entry = std::move(value->series[index]);
            value->series.erase(value->series.begin() + static_cast<std::ptrdiff_t>(index));
            std::vector<FigureSamples> moved;
            std::vector<FigureSamples> rest;
            for (auto& s : kept)
            {
                if (s.series_index == index)
                    moved.push_back(std::move(s));
                else
                    rest.push_back(std::move(s));
            }
            kept = std::move(rest);
            for (auto& s : kept)
                if (s.series_index > index)
                    --s.series_index;
            entry->axes      = static_cast<uint32_t>(a);
            const size_t pos = doc_series_place(*value, a, op.index);
            value->series.insert(value->series.begin() + static_cast<std::ptrdiff_t>(pos),
                                 std::move(entry));
            for (auto& s : kept)
                if (s.series_index >= pos)
                    ++s.series_index;
            for (auto& s : moved)
            {
                s.series_index = static_cast<uint32_t>(pos);
                kept.push_back(std::move(s));
            }
            continue;
        }
        if (op.kind == SeriesOp::Kind::Set)
        {
            const auto node = static_cast<PropertyNode>(op.node);
            if (node == PropertyNode::Figure)
            {
                if (!value->figure)
                    value->figure = std::make_unique<doc::fb::FigureStateT>();
                if (!doc_set_props<doc::fb::FigureStateT>(*value->figure, op, error))
                    return false;
                continue;
            }
            if (node == PropertyNode::Series || node == PropertyNode::SeriesKind)
            {
                const auto found = doc_series_index(*value, op.series);
                if (!found)
                    return fail(error, "no series has ID " + std::to_string(op.series));
                auto& entry = value->series[*found];
                if (node == PropertyNode::Series)
                {
                    if (!entry->series)
                        entry->series = std::make_unique<doc::fb::SeriesStateT>();
                    if (!doc_set_props<doc::fb::SeriesStateT>(*entry->series, op, error))
                        return false;
                    continue;
                }
                // The series type's own table: the union holds it, so the
                // merge comes back as a value and the union takes it again.
#define SPECTRA_IPC_DOC_KIND(State, Class)                         \
    if (const auto* t = entry->kind.As##State())                   \
    {                                                              \
        auto merged = doc_merge<doc::fb::State##T>(*t, op, error); \
        if (!merged)                                               \
            return false;                                          \
        doc::fb::SeriesKindUnion fresh;                            \
        fresh.Set(*merged);                                        \
        entry->kind = std::move(fresh);                            \
        continue;                                                  \
    }
                SPECTRA_DOC_SERIES_KIND(SPECTRA_IPC_DOC_KIND)
#undef SPECTRA_IPC_DOC_KIND
                return fail(error, "the series has no kind");
            }
            const auto found = doc_axes_index(*value, op.axes);
            if (!found)
                return fail(error, "no axes has ID " + std::to_string(op.axes));
            auto& entry = value->axes[*found];
            if (node == PropertyNode::Annotation)
            {
                if (entry->axes.AsAxes3DState())
                    return fail(error, "the axes is 3D");
                if (op.annotation >= entry->annotations.size())
                    return fail(error,
                                "annotation " + std::to_string(op.annotation) + " is out of range");
                if (!doc_set_props<doc::fb::AnnotationStateT>(*entry->annotations[op.annotation],
                                                              op,
                                                              error))
                    return false;
                continue;
            }
            // The axes: whichever state the entry holds.
            if (const auto* t = entry->axes.AsAxesState())
            {
                auto merged = doc_merge<doc::fb::AxesStateT>(*t, op, error);
                if (!merged)
                    return false;
                doc::fb::AxesKindUnion fresh;
                fresh.Set(*merged);
                entry->axes = std::move(fresh);
                continue;
            }
            if (const auto* t = entry->axes.AsAxes3DState())
            {
                auto merged = doc_merge<doc::fb::Axes3DStateT>(*t, op, error);
                if (!merged)
                    return false;
                doc::fb::AxesKindUnion fresh;
                fresh.Set(*merged);
                entry->axes = std::move(fresh);
                continue;
            }
            return fail(error, "the axes has no state");
        }
        // Create: the ID, the axes, the entry and the samples, then the place.
        bool taken = op.series == 0;
        for (const auto& e : value->series)
            taken = taken || (e && e->id == op.series);
        for (const auto& e : value->axes)
            taken = taken || (e && e->id == op.series);
        if (taken)
            return fail(error, "ID " + std::to_string(op.series) + " is taken");
        const auto target = doc_axes_index(*value, op.axes);
        if (!target)
            return fail(error, "no axes has ID " + std::to_string(op.axes));
        const size_t a     = *target;
        auto         entry = doc::decode<doc::fb::SeriesEntryT>(op.entry);
        if (!entry)
            return fail(error, "the entry does not verify");
        if (!doc::new_document_series(*entry))
            return fail(error, "a series kind this build does not know");
        for (size_t k = 0; k < op.samples.size(); ++k)
            if (!doc::verify_samples(op.samples[k]))
                return fail(error, "samples " + std::to_string(k) + " do not verify");
        entry->id        = op.series;
        entry->axes      = static_cast<uint32_t>(a);
        const size_t pos = doc_series_place(*value, a, op.index);
        value->series.insert(value->series.begin() + static_cast<std::ptrdiff_t>(pos),
                             std::make_unique<doc::fb::SeriesEntryT>(std::move(*entry)));
        for (auto& s : kept)
            if (s.series_index >= pos)
                ++s.series_index;
        for (size_t k = 0; k < op.samples.size(); ++k)
        {
            FigureSamples fs;
            fs.series_index = static_cast<uint32_t>(pos);
            fs.append       = k > 0;
            fs.data         = op.samples[k];
            kept.push_back(std::move(fs));
        }
    }
    doc = doc::encode(*value);
    if (samples)
        *samples = std::move(kept);
    return true;
}

bool apply_ops(Figure& figure, std::span<const SeriesOp> ops, OpsMode mode, std::string* error)
{
    std::string why;
    if (mode == OpsMode::Strict)
    {
        // Validate every op against the figure the ops before it leave.
        std::set<uint64_t> present = series_ids(figure);
        bool               ok      = true;
        for (const SeriesOp& op : ops)
        {
            if (op.kind == SeriesOp::Kind::Remove)
            {
                if (op.series == 0 || present.count(op.series) == 0)
                {
                    why = "no series has ID " + std::to_string(op.series);
                    ok  = false;
                    break;
                }
                present.erase(op.series);
            }
            else if (op.kind == SeriesOp::Kind::Move)
            {
                if (op.series == 0 || present.count(op.series) == 0)
                {
                    why = "no series has ID " + std::to_string(op.series);
                    ok  = false;
                    break;
                }
                if (!find_axes(figure, op.axes))
                {
                    why = "no axes has ID " + std::to_string(op.axes);
                    ok  = false;
                    break;
                }
            }
            else if (op.kind == SeriesOp::Kind::Set)
            {
                if (!check_set(figure, ops, op, present, &why))
                {
                    ok = false;
                    break;
                }
            }
            else
            {
                if (!check_create(figure, op, present, &why))
                {
                    ok = false;
                    break;
                }
                present.insert(op.series);
            }
        }
        if (!ok)
            return fail(error, std::move(why));
        for (const SeriesOp& op : ops)
        {
            if (op.kind == SeriesOp::Kind::Remove)
            {
                if (const auto where = find_series(figure, op.series))
                    where->axes->remove_series(where->index);
            }
            else if (op.kind == SeriesOp::Kind::Move)
            {
                if (!apply_move(figure, op, &why))
                    return fail(error, std::move(why));
            }
            else if (op.kind == SeriesOp::Kind::Set)
            {
                if (!apply_set(figure, op, &why))
                    return fail(error, std::move(why));
            }
            else if (!apply_create(figure, op, &why))
                return fail(error, std::move(why));
        }
        return true;
    }
    // Lenient: an op already in effect is skipped; the others apply, and the
    // first that does not ends the call with its reason.
    bool failed = false;
    for (const SeriesOp& op : ops)
    {
        if (op.kind == SeriesOp::Kind::Remove)
        {
            if (const auto where = find_series(figure, op.series))
                where->axes->remove_series(where->index);
            continue;
        }
        if (op.kind == SeriesOp::Kind::Move)
        {
            const auto  where  = find_series(figure, op.series);
            AxesBase*   target = find_axes(figure, op.axes);
            std::string op_why;
            if (!where)
                op_why = "no series has ID " + std::to_string(op.series);
            else if (!target)
                op_why = "no axes has ID " + std::to_string(op.axes);
            else if (where->axes == target
                     && where->index == std::min<size_t>(op.index, target->series().size() - 1))
                continue;   // already in effect
            else if (apply_move(figure, op, &op_why))
                continue;
            failed = true;
            if (why.empty())
                why = std::move(op_why);
            continue;
        }
        if (op.kind == SeriesOp::Kind::Set)
        {
            std::string op_why;
            if (!apply_set(figure, op, &op_why))
            {
                failed = true;
                if (why.empty())
                    why = std::move(op_why);
            }
            continue;
        }
        const std::set<uint64_t> present = series_ids(figure);
        if (op.series != 0 && present.count(op.series) != 0)
            continue;
        std::string op_why;
        if (!check_create(figure, op, present, &op_why))
        {
            failed = true;
            if (why.empty())
                why = std::move(op_why);
            continue;
        }
        if (!apply_create(figure, op, &op_why))
        {
            failed = true;
            if (why.empty())
                why = std::move(op_why);
        }
    }
    if (failed)
        return fail(error, std::move(why));
    return true;
}

bool create_op_for(const Figure& figure, const Series& series, SeriesOp& out)
{
    AxesBase* axes  = nullptr;
    size_t    index = 0;
    for (AxesBase* a : figure_axes(figure))
    {
        const auto& list = a->series();
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].get() == &series)
            {
                axes  = a;
                index = i;
                break;
            }
        if (axes)
            break;
    }
    if (!axes || series.node_id() == 0 || axes->node_id() == 0)
        return false;
    auto   buffers = doc::encode_samples(series);
    size_t total   = 0;
    for (const auto& b : buffers)
        total += b.size();
    const auto entry = doc::encode(doc::capture_series_entry(series));
    total += entry.size();
    if (total > MAX_PAYLOAD_SIZE - 65536)
        return false;
    out         = SeriesOp{};
    out.kind    = SeriesOp::Kind::Create;
    out.series  = series.node_id();
    out.axes    = axes->node_id();
    out.index   = static_cast<uint32_t>(index);
    out.entry   = entry;
    out.samples = std::move(buffers);
    return true;
}

bool move_op_for(const Figure& figure, const Series& series, SeriesOp& out)
{
    AxesBase* axes  = nullptr;
    size_t    index = 0;
    for (AxesBase* a : figure_axes(figure))
    {
        const auto& list = a->series();
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].get() == &series)
            {
                axes  = a;
                index = i;
                break;
            }
        if (axes)
            break;
    }
    if (!axes || series.node_id() == 0 || axes->node_id() == 0)
        return false;
    out        = SeriesOp{};
    out.kind   = SeriesOp::Kind::Move;
    out.series = series.node_id();
    out.axes   = axes->node_id();
    out.index  = static_cast<uint32_t>(index);
    return true;
}

bool property_ops(const Figure& figure, std::span<const uint8_t> base, std::vector<SeriesOp>& out)
{
    auto value = doc::decode<doc::fb::FigureDocT>(base);
    if (!value)
        return false;
    out.clear();
    const auto keep_all = [](const auto&) { return false; };
    // The figure itself (its width and height are the window's, not sent).
    if (value->figure)
    {
        const auto live = doc::capture(figure);
        const auto drop = [](doc::FigureProp p)
        { return p == doc::FigureProp::Width || p == doc::FigureProp::Height; };
        diff_set_op(out, PropertyNode::Figure, 0, 0, value->figure.get(), live, drop);
    }
    // The axes and their annotations.
    std::unordered_map<uint64_t, AxesBase*> axes_by_id;
    for (AxesBase* a : figure_axes(figure))
        if (a->node_id() != 0)
            axes_by_id[a->node_id()] = a;
    for (const auto& e : value->axes)
    {
        if (!e || e->id == 0)
            continue;
        const auto found = axes_by_id.find(e->id);
        if (found == axes_by_id.end())
            continue;
        AxesBase* axes = found->second;
        auto*     a2   = dynamic_cast<Axes*>(axes);
        if (const auto* b = e->axes.AsAxesState())
        {
            if (a2)
                diff_set_op(out, PropertyNode::Axes, e->id, 0, b, doc::capture(*a2), keep_all);
            // Annotations only while the counts agree.
            if (a2 && a2->annotations().size() == e->annotations.size())
                for (size_t i = 0; i < e->annotations.size(); ++i)
                    if (e->annotations[i])
                        diff_set_op(out,
                                    PropertyNode::Annotation,
                                    e->id,
                                    static_cast<uint32_t>(i),
                                    e->annotations[i].get(),
                                    doc::capture(*a2->annotations()[i]),
                                    keep_all);
        }
        else if (const auto* b = e->axes.AsAxes3DState())
            if (auto* a3 = dynamic_cast<Axes3D*>(axes))
                diff_set_op(out, PropertyNode::Axes, e->id, 0, b, doc::capture(*a3), keep_all);
    }
    // The series: their state, then their kind.
    std::unordered_map<uint64_t, const Series*> series_by_id;
    for (const Series* s : doc::document_series(figure))
        if (s->node_id() != 0)
            series_by_id[s->node_id()] = s;
    for (const auto& e : value->series)
    {
        if (!e || e->id == 0 || !e->series)
            continue;
        const auto found = series_by_id.find(e->id);
        if (found == series_by_id.end())
            continue;
        const Series* live = found->second;
        diff_set_op(out,
                    PropertyNode::Series,
                    e->id,
                    0,
                    e->series.get(),
                    doc::capture(*live),
                    keep_all);
        const auto kind = doc::capture_kind(*live);
#define SPECTRA_IPC_DIFF_KIND(State, Class)   \
    if (const auto* b = e->kind.As##State())  \
        if (const auto* l = kind.As##State()) \
            diff_set_op(out, PropertyNode::SeriesKind, e->id, 0, b, *l, keep_all);
        SPECTRA_DOC_SERIES_KIND(SPECTRA_IPC_DIFF_KIND)
#undef SPECTRA_IPC_DIFF_KIND
    }
    return true;
}

}   // namespace spectra::ipc