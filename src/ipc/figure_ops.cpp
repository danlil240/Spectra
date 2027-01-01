// Structure changes by node ID (see figure_ops.hpp).

#include "ipc/figure_ops.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <tuple>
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
        if (k == 0 ? doc::apply_samples(op.samples[k], s) : doc::append_samples(op.samples[k], s))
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

// The samples @p kept holds for series @p k, from the last one that replaces
// on (those before it no longer count).
std::vector<const FigureSamples*> kept_samples(std::span<const FigureSamples> kept, size_t k)
{
    std::vector<const FigureSamples*> was;
    for (const auto& b : kept)
        if (b.series_index == k)
        {
            if (!b.append)
                was.clear();
            was.push_back(&b);
        }
    return was;
}

// A series of @p entry's type holding the samples @p was (a scratch copy a
// Points op on a document rewrites), or null when they do not apply.
std::unique_ptr<Series> scratch_series(const doc::fb::SeriesEntryT&          entry,
                                       std::span<const FigureSamples* const> was)
{
    auto s = doc::new_document_series(entry);
    if (!s)
        return nullptr;
    for (const FigureSamples* b : was)
        if (!apply_series_samples(*s, *b))
            return nullptr;
    return s;
}

// Checks the buffers of a Samples or Points op, not against a series: false
// with the reason in *why.
bool check_resample(const SeriesOp& op, std::string* why)
{
    if (op.kind == SeriesOp::Kind::Samples)
    {
        if (op.samples.empty())
            return fail(why, "a Samples op has no samples");
        for (size_t k = 0; k < op.samples.size(); ++k)
            if (!doc::verify_samples(op.samples[k]))
                return fail(why, "samples " + std::to_string(k) + " do not verify");
        return true;
    }
    if (op.samples.size() != 1 || !doc::points_in(op.samples[0]))
        return fail(why, "the points of a Points op do not verify");
    return true;
}

// The buffer of @p was that holds points [first, first + count), and where in
// it they start.  Nothing when no single one does, or its points are not
// where it put them (a buffer that keeps only the newest).
struct PointsAt
{
    const FigureSamples* block = nullptr;
    size_t               first = 0;
};

std::optional<PointsAt> points_at(std::span<const FigureSamples* const> was,
                                  size_t                                first,
                                  size_t                                count)
{
    std::optional<PointsAt> found;
    size_t                  at = 0;
    for (const FigureSamples* b : was)
    {
        const auto n = doc::points_in(b->data);
        if (!n || b->keep_points != 0)
            return std::nullopt;
        if (!found && first >= at && count <= *n && first - at <= *n - count)
            found = PointsAt{b, first - at};
        at += *n;
    }
    return found;
}

bool points_refused(const SeriesOp& op, std::string* why)
{
    return fail(why,
                "the points are not of series " + std::to_string(op.series)
                    + "'s type or reach past its last point");
}

bool points_changed(const SeriesOp& op, std::string* why)
{
    return fail(why, "the points of series " + std::to_string(op.series) + " are others now");
}

// A Points op on the points @p points keeps of a series: those it names take
// its values, others it overlaps are dropped.  False when it is refused.
bool apply_kept_points(std::vector<FigurePoints>& points, const SeriesOp& op, std::string* why)
{
    const size_t count = *doc::points_in(op.samples[0]);
    for (auto it = points.begin(); it != points.end();)
    {
        const size_t n = doc::points_in(it->data).value_or(0);
        if (it->series != op.series || it->first >= op.index + count || op.index >= it->first + n)
        {
            ++it;
            continue;
        }
        if (it->first != op.index || n != count)
        {
            it = points.erase(it);
            continue;
        }
        if (doc::samples_type_of(it->data) != doc::samples_type_of(op.samples[0]))
            return points_refused(op, why);
        if (!op.was.empty() && !doc::same_points(it->data, op.was))
            return points_changed(op, why);
        it->data = op.samples[0];
        ++it;
    }
    return true;
}

// A Samples or Points op on series @p k of a document (its entry @p entry)
// and the samples @p kept with it: Samples replaces the series' samples;
// Points rewrites them (on a scratch series) when the document keeps them,
// else changes nothing.  False with the reason in *error, @p kept unchanged.
bool doc_resample(const doc::fb::SeriesEntryT& entry,
                  size_t                       k,
                  std::vector<FigureSamples>&  kept,
                  const SeriesOp&              op,
                  std::string*                 error)
{
    if (!check_resample(op, error))
        return false;
    std::vector<FigureSamples> now;
    if (op.kind == SeriesOp::Kind::Samples)
    {
        // The samples must be of the series' type (a type this build does
        // not know is not checked).
        if (auto probe = doc::new_document_series(entry))
            for (const auto& b : op.samples)
                if (!doc::apply_samples(b, *probe))
                    return fail(error,
                                "the samples do not apply to series " + std::to_string(op.series));
        for (size_t i = 0; i < op.samples.size(); ++i)
        {
            FigureSamples s;
            s.series_index = static_cast<uint32_t>(k);
            s.append       = i > 0;
            s.data         = op.samples[i];
            now.push_back(std::move(s));
        }
    }
    else
    {
        const auto was = kept_samples(kept, k);
        if (was.empty())
            return true;   // the document does not keep them
        const size_t count = *doc::points_in(op.samples[0]);
        if (const auto at = points_at(was, op.index, count))
        {
            if (doc::samples_type_of(at->block->data) != doc::samples_type_of(op.samples[0]))
                return points_refused(op, error);
            if (!op.was.empty()
                && !doc::same_points(doc::points_slice(at->block->data, at->first, count), op.was))
                return points_changed(op, error);
            // Only this buffer changes; it is copied when another document
            // has it too.
            FigureSamples& block = kept[static_cast<size_t>(at->block - kept.data())];
            if (doc::rewrite_points(block.data.edit(), at->first, op.samples[0]))
                return true;
        }
        const auto s = scratch_series(entry, was);
        if (!s)
            return fail(error, "the series' samples do not apply to it");
        if (!op.was.empty() && !doc::same_points(doc::encode_points(*s, op.index, count), op.was))
            return points_changed(op, error);
        if (!doc::apply_points(op.samples[0], op.index, *s))
            return points_refused(op, error);
        now = series_samples(*s, static_cast<uint32_t>(k));
        if (now.empty())
            return fail(error, "the series' samples do not fit in a message");
    }
    std::erase_if(kept, [k](const FigureSamples& s) { return s.series_index == k; });
    for (auto& s : now)
        kept.push_back(std::move(s));
    return true;
}

// Applies a Samples or Points op to the series it names in @p figure, in
// place (the Series object stays).  False with the reason in *why.
bool apply_resample(Figure& figure, const SeriesOp& op, std::string* why)
{
    const auto where = find_series(figure, op.series);
    if (!where)
        return fail(why, "no series has ID " + std::to_string(op.series));
    if (!check_resample(op, why))
        return false;
    Series& s = *where->axes->series()[where->index];
    if (op.kind == SeriesOp::Kind::Points)
    {
        if (doc::apply_points(op.samples[0], op.index, s))
            return true;
        return points_refused(op, why);
    }
    if (doc::replace_samples(op.samples, s))
        return true;
    return fail(why, "the samples do not apply to series " + std::to_string(op.series));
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

// The document's Layout op: the figure's axes structure, as op.entry's
// FigureDoc (grid, axes by ID, cells, twins), replaces the document's.
// Everything is checked against @p value (as the ops before it left it)
// first; a refusal changes nothing (the reason in *error).  On success the
// grid and the axes follow the op (new ones from it, existing ones moved
// over, in document order), the series take their axes' new index and follow
// their axes in order, and @p kept's series_index follow the series.
bool doc_layout(doc::fb::FigureDocT&        value,
                std::vector<FigureSamples>& kept,
                const SeriesOp&             op,
                std::string*                error)
{
    auto layout = doc::decode<doc::fb::FigureDocT>(op.entry);   // its new entries move out
    if (!layout)
        return fail(error, "the layout does not verify");
    if (layout->grid_rows < 1 || layout->grid_rows > 256 || layout->grid_cols < 1
        || layout->grid_cols > 256)
        return fail(error, "the grid is out of range");
    // The 3D axes of the document: a layout entry without a state is one when its ID is.
    std::set<uint64_t> was_3d;
    for (const auto& e : value.axes)
        if (e && e->axes.AsAxes3DState())
            was_3d.insert(e->id);
    const auto is_3d = [&was_3d](const doc::fb::AxesEntryT& e)
    { return e.axes.AsAxes3DState() || (!e.axes.AsAxesState() && was_3d.count(e.id) != 0); };

    const size_t cells =
        static_cast<size_t>(layout->grid_rows) * static_cast<size_t>(layout->grid_cols);
    std::vector<char>              host(layout->axes.size(), 0);
    std::set<uint64_t>             ids;
    std::set<std::pair<int, bool>> cell_taken;   // a cell has a place for a 2D and a 3D axes
    for (size_t i = 0; i < layout->axes.size(); ++i)
    {
        const auto& e = layout->axes[i];
        if (!e || e->id == 0)
            return fail(error, "the layout has an axes without ID");
        if (!ids.insert(e->id).second)
            return fail(error, "ID " + std::to_string(e->id) + " is listed twice");
        if (e->cell >= 0)
        {
            host[i] = 1;
            if (e->twin_of != -1)
                return fail(error, "a host has twin_of set");
            if (static_cast<size_t>(e->cell) >= cells)
                return fail(error, "the cell is outside the grid");
            if (!cell_taken.insert({e->cell, is_3d(*e)}).second)
                return fail(error, "two hosts in one cell");
        }
        else if (e->cell == -1)
        {
            if (e->twin_of < 0 || static_cast<size_t>(e->twin_of) >= layout->axes.size()
                || !host[static_cast<size_t>(e->twin_of)])
                return fail(error, "twin_of does not name a host");
            if (is_3d(*e) || is_3d(*layout->axes[static_cast<size_t>(e->twin_of)]))
                return fail(error, "a 3D axes has no twin");
        }
        else
            return fail(error, "the cell is invalid");
    }
    {
        std::set<int> twin_taken;
        for (size_t i = 0; i < layout->axes.size(); ++i)
            if (!host[i] && !twin_taken.insert(layout->axes[i]->twin_of).second)
                return fail(error, "an axes has two twins");
    }

    // The document's axes by ID.
    std::unordered_map<uint64_t, size_t> by_id;
    for (size_t i = 0; i < value.axes.size(); ++i)
        if (value.axes[i] && value.axes[i]->id != 0)
            by_id[value.axes[i]->id] = i;
    for (size_t i = 0; i < layout->axes.size(); ++i)
    {
        const auto& e = layout->axes[i];
        if (e->axes.AsAxesState() || e->axes.AsAxes3DState())
        {
            // A new axes: its ID is no axes' or series' of the document.
            if (by_id.count(e->id) || doc_series_index(value, e->id))
                return fail(error, "ID " + std::to_string(e->id) + " is taken");
            continue;
        }
        // An existing axes: it keeps what it is in the document.
        const auto found = by_id.find(e->id);
        if (found == by_id.end())
            return fail(error, "no axes has ID " + std::to_string(e->id));
        const auto& old      = *value.axes[found->second];
        const bool  host_old = old.twin_of == -1;
        if (host[i] && !host_old)
            return fail(error, "an axes must stay a twin of the same host");
        if (!host[i] && host_old)
            return fail(error, "an axes must stay a host");
        if (!host[i])
        {
            // The twin's host keeps its ID: the list's host's ID is the
            // document twin's host's ID.
            if (old.twin_of < 0 || static_cast<size_t>(old.twin_of) >= value.axes.size()
                || !value.axes[static_cast<size_t>(old.twin_of)])
                return fail(error, "the axes' host does not exist");
            const auto& host_entry = layout->axes[static_cast<size_t>(e->twin_of)];
            if (value.axes[static_cast<size_t>(old.twin_of)]->id != host_entry->id)
                return fail(error, "the twin's host changed");
        }
    }
    for (const auto& s : value.series)
        if (s && s->axes >= value.axes.size())
            return fail(error, "a series names an axes that does not exist");
    // Axes not in the list are removed: no series may sit on one.
    for (size_t i = 0; i < value.axes.size(); ++i)
    {
        const auto& old = value.axes[i];
        if (!old || ids.count(old->id))
            continue;
        for (const auto& s : value.series)
            if (s && s->axes == i)
                return fail(error, "series on a removed axes");
    }

    // The new axes in document order: the hosts by cell (3D before 2D), each with its twin.
    std::vector<size_t> hosts;
    for (size_t i = 0; i < layout->axes.size(); ++i)
        if (host[i])
            hosts.push_back(i);
    std::sort(hosts.begin(),
              hosts.end(),
              [&layout, &is_3d](size_t a, size_t b)
              {
                  const auto place = [&](size_t i)
                  { return std::pair(layout->axes[i]->cell, !is_3d(*layout->axes[i])); };
                  return place(a) < place(b);
              });
    std::unordered_map<int, size_t> twin_of_host;
    for (size_t i = 0; i < layout->axes.size(); ++i)
        if (!host[i])
            twin_of_host[layout->axes[i]->twin_of] = i;

    std::vector<uint64_t> listed;   // the IDs in the op's order: new entries move out
    for (const auto& e : layout->axes)
        listed.push_back(e->id);

    std::vector<std::unique_ptr<doc::fb::AxesEntryT>> fresh;
    std::vector<size_t> old_to_new(value.axes.size(), std::numeric_limits<size_t>::max());
    const auto          take = [&layout, &by_id, &value, &fresh, &old_to_new](size_t i)
    {
        // The op's entry for a new axes, the document's moved over for an
        // existing one; cell and twin_of are set by the caller.
        const int                            cell = layout->axes[i]->cell;
        std::unique_ptr<doc::fb::AxesEntryT> entry;
        if (layout->axes[i]->axes.AsAxesState() || layout->axes[i]->axes.AsAxes3DState())
            entry = std::move(layout->axes[i]);
        else
        {
            const size_t old_index = by_id[layout->axes[i]->id];
            entry                  = std::move(value.axes[old_index]);
            old_to_new[old_index]  = fresh.size();
        }
        entry->cell = cell;
        return entry;
    };
    for (const size_t h : hosts)
    {
        auto entry     = take(h);
        entry->twin_of = -1;
        fresh.push_back(std::move(entry));
        const size_t host_index = fresh.size() - 1;
        const auto   found      = twin_of_host.find(h);
        if (found == twin_of_host.end())
            continue;
        auto twin_entry     = take(found->second);
        twin_entry->cell    = -1;
        twin_entry->twin_of = static_cast<int>(host_index);
        fresh.push_back(std::move(twin_entry));
    }
    // Groups that share an axis name their first axes, which may be another one now.
    for (const auto member : {&doc::fb::AxesEntryT::share_x, &doc::fb::AxesEntryT::share_y})
    {
        std::vector<int> group(fresh.size(), -1);   // the old index of its first axes
        for (size_t k = 0; k < old_to_new.size(); ++k)
        {
            if (old_to_new[k] >= fresh.size())
                continue;
            const int shares     = (*fresh[old_to_new[k]]).*member;
            group[old_to_new[k]] = shares >= 0 ? shares : static_cast<int>(k);
        }
        // A new axes joins the group of the one it names, by its place in the op.
        for (size_t i = 0; i < fresh.size(); ++i)
        {
            if (group[i] >= 0)
                continue;
            group[i]         = static_cast<int>(old_to_new.size() + i);
            const int shares = (*fresh[i]).*member;
            if (shares < 0 || static_cast<size_t>(shares) >= listed.size())
                continue;
            for (size_t j = 0; j < i; ++j)
                if (fresh[j]->id == listed[static_cast<size_t>(shares)])
                    group[i] = group[j];
        }
        std::map<int, int> first;   // the first axes of each group now
        for (size_t i = 0; i < fresh.size(); ++i)
        {
            const int now       = static_cast<int>(i);
            const int to        = first.try_emplace(group[i], now).first->second;
            (*fresh[i]).*member = to < now ? to : -1;
        }
    }
    value.axes = std::move(fresh);

    // Every series takes its axes' new index, then the series follow their
    // axes in order (stably: each axes keeps the order of its series).
    std::vector<size_t> place(value.series.size());
    for (size_t i = 0; i < value.series.size(); ++i)
    {
        place[i] = i;
        if (value.series[i])
            value.series[i]->axes = static_cast<uint32_t>(old_to_new[value.series[i]->axes]);
    }
    const auto axes_of_series = [&value](size_t i)
    { return value.series[i] ? value.series[i]->axes : std::numeric_limits<uint32_t>::max(); };
    std::stable_sort(place.begin(),
                     place.end(),
                     [&axes_of_series](size_t a, size_t b)
                     { return axes_of_series(a) < axes_of_series(b); });
    std::vector<std::unique_ptr<doc::fb::SeriesEntryT>> moved(place.size());
    std::vector<uint32_t>                               new_place(value.series.size(), 0);
    for (size_t i = 0; i < place.size(); ++i)
    {
        moved[i]            = std::move(value.series[place[i]]);
        new_place[place[i]] = static_cast<uint32_t>(i);
    }
    value.series = std::move(moved);
    for (auto& s : kept)
        s.series_index = new_place[s.series_index];
    value.grid_rows = layout->grid_rows;
    value.grid_cols = layout->grid_cols;
    return true;
}

// The figure's Layout op: op.entry's FigureDoc lays out the figure's axes
// — the grid, the axes by ID, their cells and their twins.  Everything is
// checked against the figure first; a refusal changes nothing (the reason in
// *why).  The listed hosts take their cells (the grid set to the op's), new
// axes are made with their state, annotations and node ID, twins with
// twinx() or released, and the axes the layout removes go to @p dropped
// (unshared) when it is given.
bool apply_layout(Figure&                                 figure,
                  const SeriesOp&                         op,
                  std::vector<std::unique_ptr<AxesBase>>* dropped,
                  std::string*                            why)
{
    const auto layout = doc::decode<doc::fb::FigureDocT>(op.entry);
    if (!layout)
    {
        *why = "the layout does not verify";
        return false;
    }
    if (layout->grid_rows < 1 || layout->grid_rows > 256 || layout->grid_cols < 1
        || layout->grid_cols > 256)
    {
        *why = "the grid is out of range";
        return false;
    }
    const size_t cells =
        static_cast<size_t>(layout->grid_rows) * static_cast<size_t>(layout->grid_cols);
    // The figure's axes by ID (3D ones, then a host and its twin): an entry
    // without a state names one of them.
    std::set<uint64_t> ids_3d;
    for (const auto& a : figure.all_axes())
        if (a)
            ids_3d.insert(a->node_id());
    std::set<uint64_t> ids = ids_3d;
    for (const auto& a : figure.axes())
    {
        if (!a)
            continue;
        ids.insert(a->node_id());
        if (const Axes* twin = a->twin())
            ids.insert(twin->node_id());
    }
    for (const auto& e : layout->axes)
    {
        if (!e || e->id == 0)
        {
            *why = "the layout has an axes without ID";
            return false;
        }
        if (e->cell >= 0)
        {
            if (static_cast<size_t>(e->cell) >= cells)
            {
                *why = "the cell is outside the grid";
                return false;
            }
        }
        else if (e->cell != -1)
        {
            *why = "the cell is invalid";
            return false;
        }
        if (!e->axes.AsAxesState() && !e->axes.AsAxes3DState() && ids.count(e->id) == 0)
        {
            *why = "no axes has ID " + std::to_string(e->id);
            return false;
        }
    }

    const int  rows    = layout->grid_rows;
    const int  cols    = layout->grid_cols;
    const auto discard = [dropped](std::unique_ptr<AxesBase> ax)
    {
        if (dropped)
            dropped->push_back(std::move(ax));
    };

    // The twin the layout gives each host, host ID to twin ID: a host's twin
    // with that ID stays, any other is released (a new one is made below).
    std::unordered_map<uint64_t, uint64_t> twin_of_host;
    for (const auto& e : layout->axes)
    {
        if (e->cell != -1 || e->twin_of < 0)
            continue;
        const size_t h = static_cast<size_t>(e->twin_of);
        if (h < layout->axes.size() && layout->axes[h] && layout->axes[h]->cell >= 0)
            twin_of_host[layout->axes[h]->id] = e->id;
    }

    // The figure's hosts by node ID, out of the list; the unlisted twin of
    // each goes with the dropped ones.
    std::unordered_map<uint64_t, std::unique_ptr<Axes>> hosts;
    auto&                                               list = figure.axes_mut();
    for (auto& a : list)
        if (a)
            hosts[a->node_id()] = std::move(a);
    list.clear();
    for (auto& [id, host] : hosts)
    {
        const auto keep = twin_of_host.find(id);
        if (host->twin() && (keep == twin_of_host.end() || keep->second != host->twin()->node_id()))
            discard(host->release_twin());
    }

    list.resize(cells);
    for (const auto& e : layout->axes)
    {
        if (e->cell < 0)
            continue;
        const auto found = hosts.find(e->id);
        if (found == hosts.end())
            continue;   // a new axes, made below
        list[static_cast<size_t>(e->cell)] = std::move(found->second);
        hosts.erase(found);
    }
    figure.set_grid(rows, cols);

    // The 3D axes, which have a list of their own: the figure's to their cells,
    // new ones made, the ones the layout does not list dropped.
    auto&                                  list_3d = figure.all_axes_mut();
    std::vector<std::unique_ptr<AxesBase>> had_3d  = std::exchange(list_3d, {});
    for (const auto& e : layout->axes)
    {
        const auto* state = e->axes.AsAxes3DState();
        const bool  had   = ids_3d.count(e->id) != 0;
        if (e->cell < 0 || (!had && (!state || ids.count(e->id) != 0)))
            continue;   // a 2D axes
        if (!had)
        {
            Axes3D& a = figure.subplot3d(rows, cols, e->cell + 1);
            doc::apply(*state, a);
            a.set_node_id(e->id);
            continue;
        }
        const auto cell = static_cast<size_t>(e->cell);
        if (list_3d.size() <= cell)
            list_3d.resize(cell + 1);
        for (auto& a : had_3d)
            if (a && a->node_id() == e->id)
                list_3d[cell] = std::move(a);
    }
    for (auto& a : had_3d)
        if (a)
            discard(std::move(a));

    for (const auto& e : layout->axes)
    {
        if (e->cell < 0 || !e->axes.AsAxesState() || ids.count(e->id) != 0)
            continue;   // the figure already has this axes
        Axes& a = figure.subplot(rows, cols, e->cell + 1);
        doc::apply(*e->axes.AsAxesState(), a);
        a.clear_annotations();
        for (const auto& ann : e->annotations)
            if (ann)
                doc::apply(*ann, a.text(0.0f, 0.0f, ""));
        a.set_node_id(e->id);
    }
    for (const auto& e : layout->axes)
    {
        if (e->cell != -1)
            continue;
        const size_t h = e->twin_of >= 0 ? static_cast<size_t>(e->twin_of) : layout->axes.size();
        if (h >= layout->axes.size() || !layout->axes[h] || layout->axes[h]->cell < 0
            || !e->axes.AsAxesState())
            continue;   // an existing twin stays as it is
        Axes* host = list[static_cast<size_t>(layout->axes[h]->cell)].get();
        if (!host)
            continue;
        Axes& t = host->twinx();
        doc::apply(*e->axes.AsAxesState(), t);
        t.clear_annotations();
        for (const auto& ann : e->annotations)
            if (ann)
                doc::apply(*ann, t.text(0.0f, 0.0f, ""));
        t.set_node_id(e->id);
    }
    // The hosts the layout does not list: out of every share group, dropped.
    for (auto& entry : hosts)
    {
        entry.second->unshare_x();
        entry.second->unshare_y();
        discard(std::move(entry.second));
    }
    while (!list.empty() && !list.back())
        list.pop_back();
    if (figure.share_x() != ShareAxes::None)
        figure.share_x(figure.share_x());
    if (figure.share_y() != ShareAxes::None)
        figure.share_y(figure.share_y());
    // The links of the new axes, which take over the view that the others have.
    for (size_t i = 0; i < layout->axes.size(); ++i)
    {
        const auto& e = layout->axes[i];
        auto* a = ids.count(e->id) == 0 ? dynamic_cast<Axes*>(find_axes(figure, e->id)) : nullptr;
        if (!a)
            continue;
        const auto linked = [&](int index)
        {
            const auto at = static_cast<size_t>(index);
            return index >= 0 && at < i
                       ? dynamic_cast<Axes*>(find_axes(figure, layout->axes[at]->id))
                       : nullptr;
        };
        if (Axes* x = linked(e->share_x); x && figure.share_x() == ShareAxes::None)
        {
            a->clear_xlim();
            a->sharex(*x);
            if (Axes* twin = a->twin())
                twin->sharex(*a);
        }
        if (Axes* y = linked(e->share_y); y && figure.share_y() == ShareAxes::None)
        {
            a->clear_ylim();
            a->sharey(*y);
        }
    }
    figure.set_grid(rows, cols);
    return true;
}

// The Set op that gives the node of @p op its values in @p value as the ops
// before it left them: the same node and props, the node's table now as state
// (decoded the way a Set's state is decoded in apply_ops()).  False with the
// reason in *error when the node has no table to take the values from.
bool doc_invert_set(const doc::fb::FigureDocT& value,
                    const SeriesOp&            op,
                    SeriesOp&                  out,
                    std::string*               error)
{
    out.kind        = SeriesOp::Kind::Set;
    out.node        = op.node;
    out.series      = op.series;
    out.axes        = op.axes;
    out.annotation  = op.annotation;
    out.props       = op.props;
    const auto node = static_cast<PropertyNode>(op.node);
    switch (node)
    {
        case PropertyNode::Figure:
            if (!value.figure)
                return fail(error, "the figure has no state");
            out.state = doc::encode(*value.figure);
            return true;
        case PropertyNode::Series:
        case PropertyNode::SeriesKind:
        {
            const auto found = doc_series_index(value, op.series);
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
            const auto& entry = *value.series[*found];
            if (node == PropertyNode::Series)
            {
                if (!entry.series)
                    return fail(error, "the series has no state");
                out.state = doc::encode(*entry.series);
                return true;
            }
            // The series type's own table: whichever member the union holds.
            bool done = false;
#define SPECTRA_IPC_INVERT_KIND(State, Class)       \
    if (!done)                                      \
        if (const auto* t = entry.kind.As##State()) \
        {                                           \
            out.state = doc::encode(*t);            \
            done      = true;                       \
        }
            SPECTRA_DOC_SERIES_KIND(SPECTRA_IPC_INVERT_KIND)
#undef SPECTRA_IPC_INVERT_KIND
            if (done)
                return true;
            return fail(error, "the series has no kind");
        }
        case PropertyNode::Axes:
        case PropertyNode::Annotation:
        {
            const auto found = doc_axes_index(value, op.axes);
            if (!found)
                return fail(error, "no axes has ID " + std::to_string(op.axes));
            const auto& entry = *value.axes[*found];
            if (node == PropertyNode::Annotation)
            {
                if (entry.axes.AsAxes3DState())
                    return fail(error, "the axes is 3D");
                if (op.annotation >= entry.annotations.size())
                    return fail(error,
                                "annotation " + std::to_string(op.annotation) + " is out of range");
                out.state = doc::encode(*entry.annotations[op.annotation]);
                return true;
            }
            if (const auto* t = entry.axes.AsAxesState())
                out.state = doc::encode(*t);
            else if (const auto* t = entry.axes.AsAxes3DState())
                out.state = doc::encode(*t);
            else
                return fail(error, "the axes has no state");
            return true;
        }
        default:
            return fail(error, "unknown node " + std::to_string(op.node));
    }
}

// The Layout op that puts the structure of @p value back: the grid and the
// axes as they are now, in their order.  An axes the forward op @p op does
// not list (one it removes) comes back with its state and annotations; the
// ones it lists keep theirs without them.
bool doc_invert_layout(const doc::fb::FigureDocT& value,
                       const SeriesOp&            op,
                       SeriesOp&                  out,
                       std::string*               error)
{
    const auto layout = doc::decode<doc::fb::FigureDocT>(op.entry);
    if (!layout)
        return fail(error, "the layout does not verify");
    std::set<uint64_t> listed;
    for (const auto& e : layout->axes)
        if (e)
            listed.insert(e->id);
    doc::fb::FigureDocT fresh;
    fresh.grid_rows = value.grid_rows;
    fresh.grid_cols = value.grid_cols;
    // The list keeps the document's order, so twin_of (a document index)
    // stays right as a list index; an empty slot would shift it.
    for (const auto& e : value.axes)
    {
        if (!e)
            return fail(error, "the document has an empty axes slot");
        auto fe     = std::make_unique<doc::fb::AxesEntryT>();
        fe->id      = e->id;
        fe->cell    = e->cell;
        fe->twin_of = e->twin_of;
        if (!listed.count(e->id))
        {
            if (const auto* st = e->axes.AsAxesState())
                fe->axes.Set(doc::fb::AxesStateT(*st));   // the union copies
            else if (const auto* st = e->axes.AsAxes3DState())
                fe->axes.Set(doc::fb::Axes3DStateT(*st));
            fe->share_x = e->share_x;
            fe->share_y = e->share_y;
            for (const auto& ann : e->annotations)
                if (ann)
                    fe->annotations.push_back(std::make_unique<doc::fb::AnnotationStateT>(*ann));
        }
        fresh.axes.push_back(std::move(fe));
    }
    out.kind  = SeriesOp::Kind::Layout;
    out.entry = doc::encode(fresh);
    return true;
}

// The op that undoes @p op on the document @p value and its samples @p kept,
// as the ops before it left them (invert_ops(), figure_ops.hpp).  False with
// the reason in *error when the op does not apply to the document.
bool doc_invert(const doc::fb::FigureDocT&     value,
                std::span<const FigureSamples> kept,
                std::span<const FigurePoints>  points,
                const SeriesOp&                op,
                SeriesOp&                      out,
                std::string*                   error)
{
    out = SeriesOp{};
    switch (op.kind)
    {
        case SeriesOp::Kind::Remove:
        {
            const auto found = doc_series_index(value, op.series);
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
            const size_t   k = *found;
            const uint32_t a = value.series[k]->axes;
            if (a >= value.axes.size() || !value.axes[a])
                return fail(error, "the series' axes does not exist");
            size_t place = 0;
            for (size_t i = 0; i < k; ++i)
                if (value.series[i] && value.series[i]->axes == a)
                    ++place;
            out.kind   = SeriesOp::Kind::Create;
            out.series = op.series;
            out.axes   = value.axes[a]->id;
            out.index  = static_cast<uint32_t>(place);
            out.entry  = doc::encode(*value.series[k]);
            for (const auto& s : kept)
                if (s.series_index == k)
                    out.samples.push_back(s.data.bytes());
            return true;
        }
        case SeriesOp::Kind::Create:
            out.kind   = SeriesOp::Kind::Remove;
            out.series = op.series;
            return true;
        case SeriesOp::Kind::Move:
        {
            const auto found = doc_series_index(value, op.series);
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
            const size_t   i = *found;
            const uint32_t a = value.series[i]->axes;
            if (a >= value.axes.size() || !value.axes[a])
                return fail(error, "the series' axes does not exist");
            size_t place = 0;
            for (size_t j = 0; j < i; ++j)
                if (value.series[j] && value.series[j]->axes == a)
                    ++place;
            out.kind   = SeriesOp::Kind::Move;
            out.series = op.series;
            out.axes   = value.axes[a]->id;
            out.index  = static_cast<uint32_t>(place);
            return true;
        }
        case SeriesOp::Kind::Set:
            return doc_invert_set(value, op, out, error);
        case SeriesOp::Kind::Layout:
            return doc_invert_layout(value, op, out, error);
        case SeriesOp::Kind::Samples:
        case SeriesOp::Kind::Points:
        {
            // The same op with what the series had: its samples, or the
            // points the op overwrites.
            const auto found = doc_series_index(value, op.series);
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
            if (!check_resample(op, error))
                return false;
            const auto was = kept_samples(kept, *found);
            if (was.empty() && op.kind == SeriesOp::Kind::Points)
                for (const FigurePoints& p : points)
                    if (p.series == op.series && p.first == op.index
                        && doc::points_in(p.data) == doc::points_in(op.samples[0])
                        && doc::samples_type_of(p.data) == doc::samples_type_of(op.samples[0]))
                    {
                        out.kind    = op.kind;
                        out.series  = op.series;
                        out.index   = op.index;
                        out.samples = {p.data};
                        out.was     = op.samples[0];
                        return true;
                    }
            if (was.empty())
                return fail(error,
                            "the document does not keep the samples of series "
                                + std::to_string(op.series));
            out.kind   = op.kind;
            out.series = op.series;
            if (op.kind == SeriesOp::Kind::Samples)
            {
                for (const FigureSamples* b : was)
                    out.samples.push_back(b->data.bytes());
                return true;
            }
            const size_t         count = *doc::points_in(op.samples[0]);
            std::vector<uint8_t> old;
            if (const auto at = points_at(was, op.index, count))
                old = doc::points_slice(at->block->data, at->first, count);
            else if (const auto s = scratch_series(*value.series[*found], was))
                old = doc::encode_points(*s, op.index, count);
            if (old.empty() || doc::samples_type_of(old) != doc::samples_type_of(op.samples[0]))
                return points_refused(op, error);
            out.index = op.index;
            out.was   = op.samples[0];
            out.samples.push_back(std::move(old));
            return true;
        }
    }
    return fail(error, "unknown op kind " + std::to_string(static_cast<uint8_t>(op.kind)));
}

}   // namespace

namespace
{

// apply_ops() on a document in its parts (@p samples and @p points may be
// null).
bool apply_to_document(std::vector<uint8_t>&       doc,
                       std::vector<FigureSamples>* samples,
                       std::vector<FigurePoints>*  points,
                       std::span<const SeriesOp>   ops,
                       std::string*                error)
{
    auto value = doc::decode<doc::fb::FigureDocT>(doc);
    if (!value)
        return fail(error, "the document does not verify");
    // A single Points op changes nothing when it is refused: no copy to go
    // back to.
    const bool in_place = samples && ops.size() == 1 && ops[0].kind == SeriesOp::Kind::Points;
    std::vector<FigureSamples> copy =
        samples && !in_place ? *samples : std::vector<FigureSamples>{};
    std::vector<FigureSamples>& kept        = in_place ? *samples : copy;
    std::vector<FigurePoints>   kept_points = points ? *points : std::vector<FigurePoints>{};
    for (const SeriesOp& op : ops)
    {
        if (op.kind == SeriesOp::Kind::Remove)
        {
            const auto found = doc_series_index(*value, op.series);
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
            std::erase_if(kept_points,
                          [&op](const FigurePoints& p) { return p.series == op.series; });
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
        if (op.kind == SeriesOp::Kind::Layout)
        {
            if (!doc_layout(*value, kept, op, error))
                return false;
            continue;
        }
        if (op.kind == SeriesOp::Kind::Samples || op.kind == SeriesOp::Kind::Points)
        {
            const auto found = doc_series_index(*value, op.series);
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
            if (!check_resample(op, error))
                return false;
            if (op.kind == SeriesOp::Kind::Samples)
                std::erase_if(kept_points,
                              [&op](const FigurePoints& p) { return p.series == op.series; });
            else if (!apply_kept_points(kept_points, op, error))
                return false;
            if (!doc_resample(*value->series[*found], *found, kept, op, error))
                return false;
            continue;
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
    if (samples && !in_place)
        *samples = std::move(kept);
    if (points)
        *points = std::move(kept_points);
    return true;
}

}   // namespace

bool apply_ops(std::vector<uint8_t>&       doc,
               std::vector<FigureSamples>* samples,
               std::span<const SeriesOp>   ops,
               std::string*                error)
{
    return apply_to_document(doc, samples, nullptr, ops, error);
}

bool apply_ops(FigureDocument& d, std::span<const SeriesOp> ops, std::string* error)
{
    return apply_to_document(d.doc, &d.samples, &d.points, ops, error);
}

bool invert_ops(const FigureDocument&     before,
                std::span<const SeriesOp> ops,
                std::vector<SeriesOp>&    inverse,
                std::string*              error)
{
    FigureDocument cur = before;
    inverse.clear();
    for (const SeriesOp& op : ops)
    {
        // The inverse of one op is found on the document the ops before it
        // left, then the op is applied to move on.  (Not a last Points op:
        // doc_invert() checked it, and applying it would copy a buffer.)
        auto value = doc::decode<doc::fb::FigureDocT>(cur.doc);
        if (!value)
            return fail(error, "the document does not verify");
        SeriesOp inv;
        if (!doc_invert(*value, cur.samples, cur.points, op, inv, error))
            return false;
        inverse.push_back(std::move(inv));
        if (&op == &ops.back() && op.kind == SeriesOp::Kind::Points)
            break;
        if (!apply_ops(cur, std::span(&op, 1), error))
            return false;
    }
    std::reverse(inverse.begin(), inverse.end());
    return true;
}

size_t ops_bytes(std::span<const SeriesOp> ops)
{
    size_t n = 0;
    for (const SeriesOp& op : ops)
    {
        n += op.entry.size() + op.state.size() + op.was.size();
        for (const auto& b : op.samples)
            n += b.size();
    }
    return n;
}

bool apply_ops(Figure&                                 figure,
               std::span<const SeriesOp>               ops,
               OpsMode                                 mode,
               std::string*                            error,
               std::vector<std::unique_ptr<AxesBase>>* dropped)
{
    std::string why;
    if (mode == OpsMode::Strict)
    {
        // A Layout op rearranges the axes as a whole: the list is checked
        // against the figure as a document, and refused as one refuses it.
        // So is a list with a Samples or Points op and other ops: the
        // document applies each op to the series and samples the ops before
        // it leave (made, removed, moved, resampled), which checks on the
        // figure as it is cannot see.  A single Samples or Points op is
        // checked on its series below, without copying the figure.
        bool layout = false;
        bool sample = false;
        for (const SeriesOp& op : ops)
        {
            layout = layout || op.kind == SeriesOp::Kind::Layout;
            sample =
                sample || op.kind == SeriesOp::Kind::Samples || op.kind == SeriesOp::Kind::Points;
        }
        if (layout || (sample && ops.size() > 1))
        {
            // With the samples, so that Points ops are checked against the
            // samples the ops before them leave (a figure whose samples
            // cannot be captured is checked without them).
            std::string w;
            if (auto full = capture_figure_document(figure, 0))
            {
                if (!apply_ops(full->doc, &full->samples, ops, &w))
                    return fail(error, std::move(w));
            }
            else
            {
                auto d = doc::encode(doc::capture_document(figure));
                if (!apply_ops(d, nullptr, ops, &w))
                    return fail(error, std::move(w));
            }
        }
        if (layout)
        {
            // The document takes any samples: a Samples op on a series of the
            // figure that no op before it removed or made must fit the series.
            std::set<uint64_t> remade;
            for (const SeriesOp& op : ops)
            {
                if (op.kind == SeriesOp::Kind::Samples && !remade.count(op.series))
                {
                    const auto where = find_series(figure, op.series);
                    if (where
                        && !doc::replace_samples(op.samples,
                                                 *where->axes->series()[where->index],
                                                 true))
                        return fail(
                            error,
                            "the samples do not apply to series " + std::to_string(op.series));
                }
                if (op.kind == SeriesOp::Kind::Remove || op.kind == SeriesOp::Kind::Create)
                    remade.insert(op.series);
            }
        }
        else
        {
            // Validate every op against the figure the ops before it leave.
            std::set<uint64_t> present = series_ids(figure);
            // Series whose samples an op before changes (their points and
            // samples are not checked against the figure as it is).
            std::set<uint64_t> resampled;
            // The last Samples op of each of them: the figure does not show
            // its samples yet, so a Points op on such a series is checked
            // against those buffers.
            std::map<uint64_t, const SeriesOp*> last_samples;
            // Series an op before removes or makes: the figure's series of
            // that ID (if any) is not the one a later op changes.  A Samples
            // op keeps its series, so each one on any other series is checked
            // against the series as it is.
            std::set<uint64_t> remade;
            bool               ok = true;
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
                    resampled.insert(op.series);
                    remade.insert(op.series);
                    last_samples.erase(op.series);
                }
                else if (op.kind == SeriesOp::Kind::Samples || op.kind == SeriesOp::Kind::Points)
                {
                    if (op.series == 0 || present.count(op.series) == 0)
                    {
                        why = "no series has ID " + std::to_string(op.series);
                        ok  = false;
                        break;
                    }
                    if (!check_resample(op, &why))
                    {
                        ok = false;
                        break;
                    }
                    const auto where = find_series(figure, op.series);
                    if (op.kind == SeriesOp::Kind::Points)
                    {
                        const auto last = last_samples.find(op.series);
                        if (last != last_samples.end())
                        {
                            // The figure does not show the new samples yet:
                            // the points are checked against the last Samples
                            // op's first buffer.
                            const std::vector<uint8_t>& base = last->second->samples.front();
                            const auto                  want = doc::samples_type_of(base);
                            const auto                  got  = doc::samples_type_of(op.samples[0]);
                            const auto                  room = doc::points_in(base);
                            const auto                  n    = doc::points_in(op.samples[0]);
                            if (want != got || !room || !n || op.index + *n > *room)
                            {
                                why = "the points are not of series " + std::to_string(op.series)
                                      + "'s type or reach past its last point";
                                ok = false;
                                break;
                            }
                        }
                        else if (where && !resampled.count(op.series)
                                 && !doc::apply_points(op.samples[0],
                                                       op.index,
                                                       *where->axes->series()[where->index],
                                                       true))
                        {
                            why = "the points are not of series " + std::to_string(op.series)
                                  + "'s type or reach past its last point";
                            ok = false;
                            break;
                        }
                        // Of several ops the document checked this above, each
                        // on the points the ops before it left.
                        else if (where && ops.size() == 1 && !op.was.empty()
                                 && !doc::same_points(
                                     doc::encode_points(*where->axes->series()[where->index],
                                                        op.index,
                                                        *doc::points_in(op.samples[0])),
                                     op.was))
                        {
                            ok = points_changed(op, &why);
                            break;
                        }
                    }
                    if (op.kind == SeriesOp::Kind::Samples && where && !remade.count(op.series)
                        && !doc::replace_samples(op.samples,
                                                 *where->axes->series()[where->index],
                                                 true))
                    {
                        why = "the samples do not apply to series " + std::to_string(op.series);
                        ok  = false;
                        break;
                    }
                    if (op.kind == SeriesOp::Kind::Samples)
                    {
                        resampled.insert(op.series);
                        last_samples[op.series] = &op;
                    }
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
                    remade.insert(op.series);
                }
            }
            if (!ok)
                return fail(error, std::move(why));
        }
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
            else if (op.kind == SeriesOp::Kind::Layout)
            {
                if (!apply_layout(figure, op, dropped, &why))
                    return fail(error, std::move(why));
            }
            else if (op.kind == SeriesOp::Kind::Samples || op.kind == SeriesOp::Kind::Points)
            {
                if (!apply_resample(figure, op, &why))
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
        if (op.kind == SeriesOp::Kind::Layout)
        {
            std::string op_why;
            if (!apply_layout(figure, op, dropped, &op_why))
            {
                failed = true;
                if (why.empty())
                    why = std::move(op_why);
            }
            continue;
        }
        if (op.kind == SeriesOp::Kind::Samples || op.kind == SeriesOp::Kind::Points)
        {
            // Applied again, they give the same samples: no skip needed.
            std::string op_why;
            if (!apply_resample(figure, op, &op_why))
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

void follow_points(const Figure& figure, std::span<SeriesOp> ops)
{
    const auto listed = figure_series(figure);
    for (SeriesOp& op : ops)
    {
        if (op.kind != SeriesOp::Kind::Points || op.was.empty())
            continue;
        const auto s = std::ranges::find(listed, op.series, &Series::node_id);
        if (s == listed.end())
            continue;
        if (const auto at = doc::find_points(**s, op.was, op.index))
            op.index = static_cast<uint32_t>(*at);
    }
}

bool create_op_for(const Figure& figure, const Series& series, SeriesOp& out, bool samples)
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
    std::vector<std::vector<uint8_t>> buffers;
    if (samples)
        buffers = doc::encode_samples(series);
    size_t total = 0;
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

bool layout_op(const Figure& figure, std::span<const uint8_t> base, SeriesOp& out)
{
    const auto value = doc::decode<doc::fb::FigureDocT>(base);
    if (!value)
        return false;
    const int rows = std::max(1, figure.grid_rows());
    const int cols = std::max(1, figure.grid_cols());

    // The IDs the base has: only the axes it does not know go with their
    // state and annotations (as add_axes_entry() captures them).
    std::set<uint64_t> known;
    for (const auto& e : value->axes)
        if (e && e->id != 0)
            known.insert(e->id);

    doc::fb::FigureDocT fresh;
    fresh.grid_rows = rows;
    fresh.grid_cols = cols;
    // The first of the axes listed so far that is one of @p peers, as in a document.
    const auto first_of = [&fresh](const std::vector<Axes*>& peers)
    {
        const auto at = std::ranges::find_if(
            fresh.axes,
            [&](const auto& e) {
                return std::ranges::any_of(peers,
                                           [&](const Axes* p) { return p->node_id() == e->id; });
            });
        return at == fresh.axes.end() ? -1 : static_cast<int>(at - fresh.axes.begin());
    };
    const auto add = [&](const auto& axes, int cell, int twin_of)
    {
        auto e     = std::make_unique<doc::fb::AxesEntryT>();
        e->id      = axes.node_id();
        e->cell    = cell;
        e->twin_of = twin_of;
        if (!known.count(e->id))
        {
            e->axes.Set(doc::capture(axes));
            if constexpr (std::is_same_v<std::decay_t<decltype(axes)>, Axes>)
            {
                if (twin_of < 0 && figure.share_x() == ShareAxes::None)
                    e->share_x = first_of(axes.shared_x_axes());
                if (figure.share_y() == ShareAxes::None)
                    e->share_y = first_of(axes.shared_y_axes());
                for (const auto& ann : axes.annotations())
                    if (ann)
                        e->annotations.push_back(
                            std::make_unique<doc::fb::AnnotationStateT>(doc::capture(*ann)));
            }
        }
        fresh.axes.push_back(std::move(e));
    };
    for (size_t i = 0; i < std::max(figure.axes().size(), figure.all_axes().size()); ++i)
    {
        if (i < figure.all_axes().size() && figure.all_axes()[i])
        {
            const auto* a3 = dynamic_cast<const Axes3D*>(figure.all_axes()[i].get());
            if (!a3 || a3->node_id() == 0)
                return false;
            add(*a3, static_cast<int>(i), -1);
        }
        const Axes* axes = i < figure.axes().size() ? figure.axes()[i].get() : nullptr;
        if (!axes)
            continue;   // an empty cell
        if (axes->node_id() == 0)
            return false;
        add(*axes, static_cast<int>(i), -1);
        if (const Axes* twin = axes->twin())
        {
            if (twin->node_id() == 0)
                return false;
            add(*twin, -1, static_cast<int>(fresh.axes.size() - 1));
        }
    }

    // The same structure as the base: nothing to send.  Each entry as
    // (ID, cell, the ID of its host: 0 for a host).
    const auto shape = [](const doc::fb::FigureDocT& d)
    {
        std::vector<std::tuple<uint64_t, int, uint64_t>> out;
        out.reserve(d.axes.size());
        for (const auto& e : d.axes)
            if (e)
            {
                const size_t host = static_cast<size_t>(e->twin_of);
                out.emplace_back(e->id,
                                 e->cell,
                                 e->twin_of < 0 || host >= d.axes.size() || !d.axes[host]
                                     ? 0u
                                     : d.axes[host]->id);
            }
        return out;
    };
    if (std::max(1, value->grid_rows) == rows && std::max(1, value->grid_cols) == cols
        && shape(*value) == shape(fresh))
        return false;

    out       = SeriesOp{};
    out.kind  = SeriesOp::Kind::Layout;
    out.entry = doc::encode(fresh);
    return true;
}

bool property_ops(const Figure&                  figure,
                  std::span<const uint8_t>       base,
                  std::vector<SeriesOp>&         out,
                  std::span<const Series* const> skip)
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
        if (s->node_id() != 0 && std::ranges::find(skip, s) == skip.end())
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

namespace
{

// True when @p series' samples are not those document @p before keeps for
// its series @p k (the buffers as series_samples() cuts them).
bool samples_differ(const FigureDocument& before, size_t k, const Series& series)
{
    std::vector<const SharedBytes*> was;
    for (const auto& b : before.samples)
        if (b.series_index == k)
        {
            if (!b.append)
                was.clear();
            was.push_back(&b.data);
        }
    const auto now = series_samples(series, static_cast<uint32_t>(k));
    if (now.size() != was.size())
        return true;
    for (size_t i = 0; i < now.size(); ++i)
        if (now[i].data != *was[i])
            return true;
    return false;
}

}   // namespace

bool structure_ops(const Figure&          figure,
                   const FigureDocument&  before,
                   std::vector<SeriesOp>& out,
                   const StructureDiff&   diff,
                   std::string*           error)
{
    const auto value = doc::decode<doc::fb::FigureDocT>(before.doc);
    if (!value)
        return fail(error, "the document does not decode");
    const auto in = [](std::span<const Series* const> list, const Series* s)
    { return std::ranges::find(list, s) != list.end(); };

    // The figure: its axes, and its series by ID with their axes (not the
    // leaving ones).
    const std::vector<AxesBase*>                axes = figure_axes(figure);
    std::set<uint64_t>                          axes_ids;
    std::unordered_map<uint64_t, const Series*> live;
    for (const AxesBase* a : axes)
    {
        if (a->node_id() == 0)
            return fail(error, "an axes has no node ID");
        axes_ids.insert(a->node_id());
        for (const auto& s : a->series())
        {
            if (!s || in(diff.leaving, s.get()))
                continue;
            if (s->node_id() == 0)
                return fail(error, "a series has no node ID");
            if (!live.emplace(s->node_id(), s.get()).second)
                return fail(error, "two series have ID " + std::to_string(s->node_id()));
        }
    }

    // The series the document has and the figure does not show as they are.
    std::vector<SeriesOp> ops;
    std::set<uint64_t>    removed;
    for (size_t k = 0; k < value->series.size(); ++k)
    {
        const auto& e = value->series[k];
        if (!e)
            continue;
        const auto found = live.find(e->id);
        bool       gone  = found == live.end();
        if (!gone)
        {
            const Series&  s = *found->second;
            const uint64_t was_on =
                e->axes < value->axes.size() && value->axes[e->axes] ? value->axes[e->axes]->id : 0;
            gone = doc::capture_kind(s).type != e->kind.type || !axes_ids.count(was_on);
        }
        if (gone)
        {
            SeriesOp op;
            op.kind   = SeriesOp::Kind::Remove;
            op.series = e->id;
            ops.push_back(std::move(op));
            removed.insert(e->id);
        }
    }

    SeriesOp lay;
    if (layout_op(figure, before.doc, lay))
        ops.push_back(std::move(lay));

    std::vector<uint8_t> doc = before.doc;
    std::string          why;
    if (!ops.empty() && !apply_ops(doc, nullptr, ops, &why))
        return fail(error, "the removals and layout do not apply: " + why);

    // Every series at its place, in the figure's order: the places before it
    // on its axes are right already.
    for (const AxesBase* a : axes)
    {
        size_t place = 0;
        for (const auto& s : a->series())
        {
            if (!s || in(diff.leaving, s.get()))
                continue;
            const size_t i   = place++;
            const auto   now = doc::decode<doc::fb::FigureDocT>(doc);
            if (!now)
                return fail(error, "the document does not decode");
            const auto at = doc_axes_index(*now, a->node_id());
            if (!at)
                return fail(error, "no axes has ID " + std::to_string(a->node_id()));
            size_t listed = 0;
            bool   there  = false;
            for (const auto& e : now->series)
                if (e && e->axes == *at && listed++ == i)
                {
                    there = e->id == s->node_id();
                    break;
                }
            if (there)
                continue;
            SeriesOp op;
            if (doc_series_index(*now, s->node_id()))
            {
                op.kind   = SeriesOp::Kind::Move;
                op.series = s->node_id();
                op.axes   = a->node_id();
            }
            else if (!create_op_for(figure, *s, op, diff.created_samples))
                return fail(
                    error,
                    "series " + std::to_string(s->node_id()) + " does not fit in a message");
            op.index = static_cast<uint32_t>(i);   // not counting the leaving ones
            if (!apply_ops(doc, nullptr, std::span(&op, 1), &why))
                return fail(error, "a series op does not apply: " + why);
            ops.push_back(std::move(op));
        }
    }

    // Samples changed in place, of series the document has and the ops above
    // do not make again (a Create carries its samples): Samples, then Points.
    const auto kept_series = [&](const Series* s) -> std::optional<size_t>
    {
        if (!s || in(diff.leaving, s) || s->node_id() == 0 || removed.count(s->node_id()))
            return std::nullopt;
        const auto it = live.find(s->node_id());
        if (it == live.end() || it->second != s)
            return std::nullopt;
        return doc_series_index(*value, s->node_id());
    };
    std::set<uint64_t> resampled;
    for (const Series* s : diff.resampled)
    {
        const auto k = kept_series(s);
        if (!k || resampled.count(s->node_id()) || !samples_differ(before, *k, *s))
            continue;
        SeriesOp op;
        op.kind   = SeriesOp::Kind::Samples;
        op.series = s->node_id();
        for (auto& b : series_samples(*s, static_cast<uint32_t>(*k)))
            op.samples.push_back(b.data.take());
        if (op.samples.empty())
            return fail(error,
                        "series " + std::to_string(s->node_id()) + " does not fit in a message");
        resampled.insert(op.series);
        ops.push_back(std::move(op));
    }
    for (const PointsEdit& p : diff.points)
    {
        if (!kept_series(p.series) || resampled.count(p.series->node_id()) || p.count == 0)
            continue;
        SeriesOp op;
        op.kind   = SeriesOp::Kind::Points;
        op.series = p.series->node_id();
        op.index  = static_cast<uint32_t>(p.first);
        op.samples.push_back(doc::encode_points(*p.series, p.first, p.count));
        if (op.samples.front().empty() || p.first > std::numeric_limits<uint32_t>::max())
            return fail(error,
                        "points of series " + std::to_string(op.series)
                            + " are not of a line or scatter, or past its last point");
        ops.push_back(std::move(op));
    }

    std::vector<SeriesOp> props;
    if (!property_ops(figure, doc, props, diff.leaving))
        return fail(error, "the document does not decode");
    ops.insert(ops.end(),
               std::make_move_iterator(props.begin()),
               std::make_move_iterator(props.end()));
    out = std::move(ops);
    return true;
}

}   // namespace spectra::ipc