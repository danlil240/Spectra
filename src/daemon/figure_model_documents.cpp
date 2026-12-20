// FigureModel: the documents that bring a window's copy of a figure up to
// date (protocol 1.2).

#include <algorithm>
#include <optional>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series_image.hpp>
#include <unordered_map>

#include "figure_model.hpp"

#include "../agent/live_series_index.hpp"
#include "../doc/doc_state.hpp"
#include "../ipc/figure_ops.hpp"

namespace spectra::daemon
{

namespace
{

// Ops that are not part of one figure's document: they still reach the
// windows as STATE_DIFF.
bool outside_document(ipc::DiffOp::Type t)
{
    switch (t)
    {
        case ipc::DiffOp::Type::SET_KNOB_VALUE:
        case ipc::DiffOp::Type::ADD_FIGURE:
        case ipc::DiffOp::Type::REMOVE_FIGURE:
        case ipc::DiffOp::Type::SET_ANIM_PLAYBACK:
        case ipc::DiffOp::Type::SET_LIVE_FPS:
            return true;
        default:
            return false;
    }
}

// The series of @p fig in document order, by instance id.
std::vector<uint64_t> series_ids(const Figure& fig)
{
    std::vector<uint64_t> ids;
    for (const Series* s : ipc::figure_series(fig))
        ids.push_back(s->instance_id());
    return ids;
}

// The newest @p points points of a line or scatter series, as STATE_SAMPLES
// blocks that append them; empty when the series has fewer (trimmed past
// them) or is of another type.
std::vector<ipc::FigureSamples> newest_points(const Series& s,
                                              uint32_t      index,
                                              size_t        points,
                                              uint32_t      keep)
{
    std::span<const float> xs, ys;
    if (auto* line = dynamic_cast<const LineSeries*>(&s))
    {
        xs = line->x_data();
        ys = line->y_data();
    }
    else if (auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        xs = sc->x_data();
        ys = sc->y_data();
    }
    if (points == 0 || points > xs.size() || xs.size() != ys.size())
        return {};
    const size_t first = xs.size() - points;
    return ipc::appended_samples(s, index, xs.subspan(first), ys.subspan(first), keep);
}

}   // namespace

std::optional<ipc::FigureDocument> FigureModel::capture(FigureData& fd)
{
    auto d = ipc::capture_figure_document(*fd.live, fd.id);
    if (!d)
        return std::nullopt;
    d->window_group = fd.window_group;
    d->live_fps     = fd.live_fps;
    fd.sent_doc     = d->doc;
    fd.sent_series  = series_ids(*fd.live);
    fd.new_samples.clear();
    fd.appended.clear();
    return d;
}

std::optional<ipc::FigureDocument> FigureModel::restructure(FigureData&                  fd,
                                                            const std::vector<uint64_t>& ids,
                                                            std::vector<uint8_t>         doc,
                                                            std::vector<int32_t>&        from)
{
    const auto all = ipc::figure_series(*fd.live);
    from.assign(ids.size(), -1);
    ipc::FigureDocument d;
    d.figure_id    = fd.id;
    d.window_group = fd.window_group;
    d.live_fps     = fd.live_fps;
    d.doc          = std::move(doc);
    auto add       = [&](std::vector<ipc::FigureSamples> blocks)
    {
        for (auto& b : blocks)
            d.samples.push_back(std::move(b));
    };
    for (uint32_t i = 0; i < ids.size(); ++i)
    {
        const auto was = std::find(fd.sent_series.begin(), fd.sent_series.end(), ids[i]);
        const bool replaced =
            std::find(fd.new_samples.begin(), fd.new_samples.end(), ids[i]) != fd.new_samples.end();
        const auto appended = std::find_if(fd.appended.begin(),
                                           fd.appended.end(),
                                           [&](const auto& a) { return a.id == ids[i]; });
        if (was != fd.sent_series.end() && !replaced)
        {
            // The windows have its samples: at most its new points follow.
            from[i] = static_cast<int32_t>(was - fd.sent_series.begin());
            if (appended == fd.appended.end())
                continue;
            auto tail = newest_points(*all[i], i, appended->points, appended->keep);
            if (!tail.empty())
            {
                add(std::move(tail));
                continue;
            }
        }
        // A new series, or new samples: whole.
        auto blocks = ipc::series_samples(*all[i], i);
        if (blocks.empty())
            return std::nullopt;
        add(std::move(blocks));
    }
    fd.sent_doc    = d.doc;
    fd.sent_series = ids;
    fd.new_samples.clear();
    fd.appended.clear();
    return d;
}

bool FigureModel::attach_document(uint64_t figure_id, ipc::FigureDocument document)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    document.figure_id = figure_id;
    auto live          = ipc::build_figure(document);
    if (!live)
        return false;
    FigureData& fd  = it->second;
    fd.live         = std::move(live);
    fd.sent_doc     = std::move(document.doc);
    fd.sent_series  = series_ids(*fd.live);
    fd.from_app     = true;
    fd.window_group = document.window_group;
    fd.live_fps     = document.live_fps;
    fd.axes.clear();
    fd.series.clear();
    fd.follow_axes.clear();
    fd.new_samples.clear();
    fd.appended.clear();
    bump_revision();
    return true;
}

bool FigureModel::set_document_properties(uint64_t figure_id, std::vector<uint8_t> doc)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.from_app || !it->second.live)
        return false;
    FigureData& fd = it->second;
    if (!ipc::update_figure(*fd.live, fd.sent_doc, doc))
    {
        SPECTRA_LOG_WARN("daemon",
                         "figure {}: the app's properties do not apply to its figure",
                         figure_id);
        return false;
    }
    fd.sent_doc = std::move(doc);
    bump_revision();
    return true;
}

bool FigureModel::store_document_samples(uint64_t figure_id, ipc::FigureSamples samples)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.from_app || !it->second.live)
        return false;
    FigureData& fd = it->second;
    if (!ipc::apply_figure_samples(*fd.live, samples))
    {
        // A series that takes no new samples in place (a box plot or violin
        // that has data): the figure is built again from its document with
        // them, as a window builds it from its cache.
        auto d = ipc::capture_figure_document(*fd.live, figure_id);
        if (!d)
            return false;
        d->store(std::move(samples));
        auto rebuilt = ipc::build_figure(*d);
        if (!rebuilt)
            return false;
        fd.live        = std::move(rebuilt);
        fd.sent_series = series_ids(*fd.live);
    }
    bump_revision();
    return true;
}

std::optional<ipc::FigureDocument> FigureModel::document(uint64_t figure_id, bool samples) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.live)
        return std::nullopt;
    const FigureData&                  fd = it->second;
    std::optional<ipc::FigureDocument> d;
    if (samples)
        d = ipc::capture_figure_document(*fd.live, fd.id);
    else
    {
        d.emplace();
        d->figure_id = fd.id;
        d->doc       = ipc::encode_figure_doc(*fd.live);
    }
    if (d)
    {
        d->window_group = fd.window_group;
        d->live_fps     = fd.live_fps;
    }
    return d;
}

bool FigureModel::is_document_figure(uint64_t figure_id) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    return it != figures_.end() && it->second.from_app;
}

std::vector<ipc::FigureDocument> FigureModel::documents(const std::vector<uint64_t>& figure_ids)
{
    std::lock_guard                  lock(mu_);
    std::vector<ipc::FigureDocument> out;
    for (uint64_t id : figure_ids)
    {
        auto it = figures_.find(id);
        if (it == figures_.end() || !it->second.live)
            continue;
        if (auto d = capture(it->second))
            out.push_back(std::move(*d));
        else
            SPECTRA_LOG_WARN("daemon", "figure {} does not fit in a document", id);
    }
    return out;
}

const Figure* FigureModel::live_figure(uint64_t figure_id)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    return it == figures_.end() ? nullptr : it->second.live.get();
}

std::vector<FigureModel::WindowUpdate> FigureModel::window_updates(
    const ipc::StateDiffPayload&         diff,
    ipc::SessionId                       sid,
    ipc::StateDiffPayload&               rest,
    const std::function<bool(uint64_t)>& shown,
    std::span<const uint64_t>            also)
{
    const auto ids = changed_figures(diff, rest, also);
    return window_updates(ids, sid, shown);
}

std::vector<uint64_t> FigureModel::changed_figures(const ipc::StateDiffPayload& diff,
                                                   ipc::StateDiffPayload&       rest,
                                                   std::span<const uint64_t>    also) const
{
    std::lock_guard lock(mu_);

    // The figures the ops changed (in their Figure already), in the order
    // they first appear, then those a request changed without an op.
    std::vector<uint64_t> changed;
    for (const auto& op : diff.ops)
    {
        auto it = figures_.find(op.figure_id);
        if (outside_document(op.type) || it == figures_.end())
        {
            // APPEND_SERIES_DATA is the backend's own: never a STATE_DIFF op.
            if (op.type != ipc::DiffOp::Type::APPEND_SERIES_DATA)
                rest.ops.push_back(op);
            continue;
        }
        if (it->second.from_app)
            continue;   // other clients' requests do not reach an app's figure
        if (std::find(changed.begin(), changed.end(), op.figure_id) == changed.end())
            changed.push_back(op.figure_id);
    }
    for (uint64_t id : also)
    {
        auto it = figures_.find(id);
        if (it != figures_.end() && !it->second.from_app
            && std::find(changed.begin(), changed.end(), id) == changed.end())
            changed.push_back(id);
    }
    return changed;
}

std::vector<FigureModel::WindowUpdate> FigureModel::window_updates(
    std::span<const uint64_t>            figure_ids,
    ipc::SessionId                       sid,
    const std::function<bool(uint64_t)>& shown)
{
    std::lock_guard lock(mu_);

    std::vector<WindowUpdate> out;
    for (uint64_t id : figure_ids)
    {
        auto it = figures_.find(id);
        if (it == figures_.end() || it->second.from_app)
            continue;   // destroyed while its update waited, or an app's
        FigureData& fd = it->second;
        if (!shown(id))
        {
            // No window has it: one that shows it later asks for its document.
            fd.new_samples.clear();
            fd.appended.clear();
            continue;
        }
        WindowUpdate         u;
        std::vector<int32_t> from;
        u.figure_id                     = id;
        std::vector<uint8_t>        doc = ipc::encode_figure_doc(*fd.live);
        const std::vector<uint64_t> ids = series_ids(*fd.live);
        if (ids != fd.sent_series || !ipc::same_document_structure(fd.sent_doc, doc))
        {
            // Axes or series added or removed: the document, which series
            // keep the samples the windows have, and the samples of the new
            // and changed ones.
            if (auto d = restructure(fd, ids, doc, from))
                u.messages = ipc::restructure_messages(*d, from, sid, 0, revision_);
            else
                SPECTRA_LOG_WARN("daemon", "figure {} does not fit in a document", fd.id);
            if (!u.messages.empty())
                out.push_back(std::move(u));
            continue;
        }

        if (doc != fd.sent_doc)
        {
            ipc::FigureDocument d;
            d.figure_id    = fd.id;
            d.window_group = fd.window_group;
            d.live_fps     = fd.live_fps;
            d.doc          = doc;
            u.messages.push_back(ipc::properties_message(d, sid, 0, revision_));
            u.properties_first = true;
            fd.sent_doc        = std::move(doc);
        }
        const auto all      = ipc::figure_series(*fd.live);
        auto       index_of = [&](uint64_t series_id) -> std::optional<uint32_t>
        {
            const auto pos = std::find(ids.begin(), ids.end(), series_id);
            if (pos == ids.end())
                return std::nullopt;
            return static_cast<uint32_t>(pos - ids.begin());
        };
        // Series whose samples were replaced go whole.
        for (uint64_t series_id : fd.new_samples)
            if (auto index = index_of(series_id))
                for (const auto& block : ipc::series_samples(*all[*index], *index))
                    u.messages.push_back(ipc::samples_message(fd.id, block, sid, 0));
        // Appended points, unless the series went whole.
        for (const auto& a : fd.appended)
        {
            auto index = index_of(a.id);
            if (!index
                || std::find(fd.new_samples.begin(), fd.new_samples.end(), a.id)
                       != fd.new_samples.end())
                continue;
            auto blocks = newest_points(*all[*index], *index, a.points, a.keep);
            if (blocks.empty())   // trimmed past the new points: the series whole
                blocks = ipc::series_samples(*all[*index], *index);
            for (const auto& block : blocks)
                u.messages.push_back(ipc::samples_message(fd.id, block, sid, 0));
        }
        fd.new_samples.clear();
        fd.appended.clear();
        if (!u.messages.empty())
            out.push_back(std::move(u));
    }
    return out;
}

bool FigureModel::apply_ops(uint64_t                       figure_id,
                            std::span<const ipc::SeriesOp> ops,
                            std::string*                   why)
{
    std::lock_guard lock(mu_);
    FigureData*     fd = owned(figure_id);
    if (!fd)
    {
        if (why)
            *why = "figure " + std::to_string(figure_id) + " is unknown or drawn by its app";
        return false;
    }

    // The slot each op touches, simulating in order (nothing changes yet):
    // a Remove marks the slot of the live series it names; a Create takes
    // the slot a window removed that series from, or a new slot past the
    // end (a new series: pasted, plotted in a window); a Move keeps its
    // series' slot.  -1: no slot (the op changes nothing of the model's).
    std::vector<bool>     sim_removed(fd->series.size());
    std::vector<uint64_t> sim_node(fd->series.size());
    for (size_t i = 0; i < fd->series.size(); ++i)
    {
        sim_removed[i] = fd->series[i].removed;
        sim_node[i]    = fd->series[i].node_id;
    }
    std::unordered_map<uint64_t, size_t> live_slot;   // node ID -> slot, live series
    for (const Series* s : ipc::figure_series(*fd->live))
    {
        if (s->node_id() == 0)
            continue;
        for (size_t i = 0; i < fd->series.size(); ++i)
            if (!fd->series[i].removed && fd->series[i].id == s->instance_id())
                live_slot[s->node_id()] = i;
    }
    std::vector<int> op_slot(ops.size(), -1);
    // The kind of the series each Remove takes out of the Figure as it is
    // now ("" for one a Create of these ops makes): a Create that brings
    // back another kind (a plot-kind change) gives its slot the new one.
    std::vector<std::string> removed_kind(ops.size());
    for (size_t k = 0; k < ops.size(); ++k)
    {
        const ipc::SeriesOp& op = ops[k];
        if (op.kind == ipc::SeriesOp::Kind::Set)
        {
            // No slot changes (followed after the ops apply), but a series
            // waiting for its topic's data shows a hidden stand-in: its
            // type's properties and its visibility wait for the data.
            const auto node = static_cast<ipc::PropertyNode>(op.node);
            const auto it   = live_slot.find(op.series);
            if ((node == ipc::PropertyNode::Series || node == ipc::PropertyNode::SeriesKind)
                && it != live_slot.end() && it->second < fd->series.size()
                && fd->series[it->second].placeholder
                && (node == ipc::PropertyNode::SeriesKind
                    || std::find(op.props.begin(),
                                 op.props.end(),
                                 static_cast<uint16_t>(doc::SeriesProp::Visible))
                           != op.props.end()))
            {
                if (why)
                    *why = "series " + std::to_string(op.series) + " has no data yet";
                return false;
            }
            continue;
        }
        if (op.series == 0)
            continue;   // a Layout takes no series slot; the rest are refused below
        if (op.kind == ipc::SeriesOp::Kind::Remove)
        {
            auto it = live_slot.find(op.series);
            if (it == live_slot.end())
                continue;
            op_slot[k]              = static_cast<int>(it->second);
            sim_removed[it->second] = true;
            sim_node[it->second]    = op.series;
            live_slot.erase(it);
            for (const Series* s : ipc::figure_series(*fd->live))
                if (s->node_id() == op.series)
                    removed_kind[k] = series_kind(*s);
        }
        else if (op.kind == ipc::SeriesOp::Kind::Move)
        {
            if (auto it = live_slot.find(op.series); it != live_slot.end())
                op_slot[k] = static_cast<int>(it->second);
        }
        else
        {
            for (size_t i = 0; i < sim_removed.size(); ++i)
                if (sim_removed[i] && sim_node[i] == op.series)
                    op_slot[k] = static_cast<int>(i);
            if (op_slot[k] >= 0)
                sim_removed[static_cast<size_t>(op_slot[k])] = false;
            else
            {
                // A new slot past the end, which later ops may name.
                op_slot[k] = static_cast<int>(sim_removed.size());
                sim_removed.push_back(false);
                sim_node.push_back(op.series);
            }
            live_slot[op.series] = static_cast<size_t>(op_slot[k]);
        }
    }

    // What the windows were sent, then the Figure: all or none, each with
    // the reason already in @p why.
    std::vector<uint8_t> doc = fd->sent_doc;
    if (!ipc::apply_ops(doc, nullptr, ops, why))
        return false;
    // A contour whose extent a Set replaces its node coordinates with: they
    // are samples, which the windows get again.  By node ID: the ops may
    // build the series again.
    std::vector<uint64_t> had_coords;
    for (const ipc::SeriesOp& op : ops)
        if (op.kind == ipc::SeriesOp::Kind::Set
            && op.node == static_cast<uint8_t>(ipc::PropertyNode::SeriesKind))
            for (const Series* s : ipc::figure_series(*fd->live))
                if (const auto* c = dynamic_cast<const ContourSeries*>(s);
                    c && s->node_id() == op.series && c->explicit_coordinates())
                    had_coords.push_back(op.series);
    std::vector<std::unique_ptr<Axes>> dropped;
    if (!ipc::apply_ops(*fd->live, ops, ipc::OpsMode::Strict, why, &dropped))
        return false;
    // A Layout op rearranged the figure's axes: the ones it removed go null
    // here (their client number stays taken; calls on them fail as on an
    // unknown axes), and the 2D axes it added follow at the end, in document
    // order.  Before the commit below: live_series() and axes_index_of() must
    // find series the ops created into a new axes.
    for (AxesBase*& ax : fd->axes)
        for (const auto& gone : dropped)
            if (gone.get() == ax)
            {
                ax = nullptr;
                break;
            }
    auto append = [&](Axes* ax)
    {
        if (!ax || fd->axes.size() >= agent::MAX_SNAPSHOT_AXES)
            return;
        const bool known =
            std::any_of(fd->axes.begin(), fd->axes.end(), [ax](AxesBase* e) { return e == ax; });
        if (!known)
            fd->axes.push_back(ax);
    };
    for (size_t i = 0; i < fd->live->axes().size(); ++i)
    {
        Axes* host = fd->live->axes()[i].get();
        if (!host)
            continue;
        append(host);
        append(host->twin());
    }

    // The live series with node ID @p node and its axes' client index (-1:
    // none), after the ops.
    auto live_series = [&](uint64_t node, int32_t& axes_index) -> const Series*
    {
        axes_index = -1;
        for (AxesBase* ax : fd->axes)
        {
            if (!ax)
                continue;
            for (const auto& sp : ax->series())
                if (sp && sp->node_id() == node)
                {
                    axes_index = axes_index_of(*fd, ax);
                    return sp.get();
                }
        }
        for (const Series* s : ipc::figure_series(*fd->live))
            if (s->node_id() == node)
                return s;
        return nullptr;
    };
    // Unsent points of a series that is now another instance (rebuilt by a
    // Create or a Move to other axes) follow it; of a removed one (0) go.
    auto retarget = [&](uint64_t from, uint64_t to)
    {
        if (from == 0 || from == to)
            return;
        if (to == 0)
        {
            fd->new_samples.erase(std::remove(fd->new_samples.begin(), fd->new_samples.end(), from),
                                  fd->new_samples.end());
            fd->appended.erase(
                std::remove_if(fd->appended.begin(),
                               fd->appended.end(),
                               [from](const FigureData::Appended& a) { return a.id == from; }),
                fd->appended.end());
            return;
        }
        std::replace(fd->new_samples.begin(), fd->new_samples.end(), from, to);
        for (auto& a : fd->appended)
            if (a.id == from)
                a.id = to;
    };

    // Commit, in op order.
    for (size_t k = 0; k < ops.size(); ++k)
    {
        const ipc::SeriesOp& op = ops[k];
        if (op_slot[k] < 0)
            continue;   // no slot for it: nothing of the model's to change
        const size_t at = static_cast<size_t>(op_slot[k]);
        if (op.kind == ipc::SeriesOp::Kind::Remove)
        {
            SeriesSlot& slot = fd->series[at];
            if (slot.removed)
                continue;   // an earlier op of these already removed it
            retarget(slot.id, 0);
            slot.removed = true;
            slot.node_id = op.series;
            slot.id      = 0;
            if (!removed_kind[k].empty())
                slot.removed_kind = removed_kind[k];
            continue;
        }

        // Create, Move: the slot takes the series the Figure has now (none
        // when a later op of these removes it again).
        int32_t       axes_index = -1;
        const Series* made       = live_series(op.series, axes_index);
        if (at == fd->series.size())
        {
            // A new series (a window's paste, plot, copy): a new slot,
            // typed and labelled as the series the window built, or as its
            // entry says when a later op removes it again.
            std::unique_ptr<Series> built;
            const Series*           kind = made;
            if (!kind)
                if (const auto entry = doc::decode<doc::fb::SeriesEntryT>(op.entry))
                    kind = (built = doc::new_document_series(*entry)).get();
            SeriesSlot slot   = kind ? slot_for_window_series(*kind) : SeriesSlot{};
            slot.removed      = true;   // taken below
            slot.node_id      = op.series;
            slot.removed_kind = kind ? series_kind(*kind) : std::string{};
            if (axes_index >= 0)
                slot.axes_index = static_cast<uint32_t>(axes_index);
            fd->series.push_back(std::move(slot));
        }
        if (at >= fd->series.size())
            continue;   // cannot happen: new slots come in op order
        SeriesSlot& slot = fd->series[at];
        if (!made)
            continue;
        if (op.kind == ipc::SeriesOp::Kind::Create && slot.removed && !slot.removed_kind.empty()
            && slot.removed_kind != series_kind(*made))
        {
            // Another kind of series in its place (a plot-kind change): the
            // slot keeps its number and axes, the rest is the new series'.
            SeriesSlot fresh = slot_for_window_series(*made);
            fresh.axes_index = slot.axes_index;
            slot             = std::move(fresh);
            slot.removed     = true;   // taken below
        }
        const uint64_t was = slot.id;
        slot.removed       = false;
        slot.id            = made->instance_id();
        if (axes_index >= 0)
            slot.axes_index = static_cast<uint32_t>(axes_index);
        if (op.kind == ipc::SeriesOp::Kind::Move)
            retarget(was, slot.id);
    }

    // Property sets: what the model keeps beside the Figure follows, as for
    // a client's set_properties().
    for (const ipc::SeriesOp& op : ops)
    {
        if (op.kind != ipc::SeriesOp::Kind::Set)
            continue;
        auto has = [&op](auto prop)
        {
            return std::find(op.props.begin(), op.props.end(), static_cast<uint16_t>(prop))
                   != op.props.end();
        };
        const auto node = static_cast<ipc::PropertyNode>(op.node);
        if (node == ipc::PropertyNode::Axes)
        {
            // Limits a window sets stop a topic-fed axes from following its
            // data.
            for (AxesBase* ax : fd->axes)
            {
                if (!ax || ax->node_id() != op.axes)
                    continue;
                const bool is3d = dynamic_cast<Axes3D*>(ax) != nullptr;
                const bool limits =
                    is3d ? has(doc::Axes3DProp::XLimits) || has(doc::Axes3DProp::YLimits)
                               || has(doc::Axes3DProp::ZLimits)
                         : has(doc::AxesProp::XLimits) || has(doc::AxesProp::YLimits);
                const int32_t index = axes_index_of(*fd, ax);
                if (limits && index >= 0)
                    fd->follow_axes.erase(std::remove(fd->follow_axes.begin(),
                                                      fd->follow_axes.end(),
                                                      static_cast<uint32_t>(index)),
                                          fd->follow_axes.end());
            }
            continue;
        }
        if (node != ipc::PropertyNode::Series && node != ipc::PropertyNode::SeriesKind)
            continue;
        int32_t       axes_index = -1;
        const Series* s          = live_series(op.series, axes_index);
        if (!s)
            continue;
        if (node == ipc::PropertyNode::SeriesKind)
        {
            if (const auto* c = dynamic_cast<const ContourSeries*>(s);
                c && !c->explicit_coordinates()
                && std::find(had_coords.begin(), had_coords.end(), op.series) != had_coords.end())
                note_samples(*fd, s);
            continue;
        }
        for (SeriesSlot& slot : fd->series)
        {
            if (slot.removed || slot.id != s->instance_id())
                continue;
            if (has(doc::SeriesProp::LineStyle))
                slot.line_style_set = true;
            if (has(doc::SeriesProp::MarkerStyle))
                slot.marker_style_set = true;
            if (has(doc::SeriesProp::Label))
                slot.name = s->label();
        }
    }

    // What the windows now have: the sent document, and its series by
    // instance id in document order.  The document, not the Figure, decides:
    // the live Figure may hold changes the windows were not sent yet.
    fd->sent_doc = std::move(doc);
    if (const auto value = doc::decode<doc::fb::FigureDocT>(fd->sent_doc))
    {
        fd->sent_series.clear();
        for (const auto& entry : value->series)
        {
            uint64_t id = 0;
            if (entry)
                for (const Series* s : ipc::figure_series(*fd->live))
                    if (s->node_id() == entry->id)
                        id = s->instance_id();
            fd->sent_series.push_back(id);
        }
    }
    bump_revision();
    return true;
}

bool FigureModel::samples_waiting(uint64_t figure_id) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    return it != figures_.end() && !it->second.new_samples.empty();
}

bool FigureModel::series_removed(uint64_t figure_id, uint32_t series_index) const
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end())
        return false;
    const auto& series = it->second.series;
    return series_index < series.size() && series[series_index].removed;
}

}   // namespace spectra::daemon
