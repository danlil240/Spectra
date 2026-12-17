// FigureModel: the Figure each window shows, and the documents that bring a
// window's copy up to date (protocol 1.2).

#include <algorithm>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

#include "../agent/live_figure_ops.hpp"
#include "../agent/live_series_index.hpp"
#include "../agent/snapshot_figure_builder.hpp"
#include "figure_model.hpp"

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

// Ops the window used to answer with a rebuild from its snapshot cache.
bool changes_structure(ipc::DiffOp::Type t)
{
    switch (t)
    {
        case ipc::DiffOp::Type::ADD_SERIES:
        case ipc::DiffOp::Type::ADD_AXES:
        case ipc::DiffOp::Type::REMOVE_SERIES:
        case ipc::DiffOp::Type::SET_SERIES_CATEGORIES:
        case ipc::DiffOp::Type::SET_FIGURE_STYLE:
            return true;
        default:
            return false;
    }
}

}   // namespace

Figure* FigureModel::ensure_live(FigureData& fd)
{
    if (fd.live)
        return fd.live.get();
    if (fd.from_app)
        return nullptr;   // an app's figure is built from its document only

    // The same build as a window's from the old snapshot.
    ipc::SnapshotFigureState s;
    s.figure_id          = fd.id;
    s.title              = fd.title;
    s.width              = fd.width;
    s.height             = fd.height;
    s.grid_rows          = fd.grid_rows;
    s.grid_cols          = fd.grid_cols;
    s.live_fps           = fd.live_fps;
    s.legend_position    = fd.legend_position;
    s.suptitle           = fd.suptitle;
    s.constrained_layout = fd.constrained_layout;
    s.share_x            = fd.share_x;
    s.share_y            = fd.share_y;
    s.style              = fd.style;
    s.axes               = fd.axes;
    s.series             = fd.series;
    fd.live              = agent::build_figure_from_snapshot(s);
    if (fd.live)
        fd.live_doc = ipc::encode_figure_doc(*fd.live);
    return fd.live.get();
}

std::optional<ipc::FigureDocument> FigureModel::capture(FigureData& fd)
{
    Figure* live = ensure_live(fd);
    if (!live)
        return std::nullopt;
    auto d = ipc::capture_figure_document(*live, fd.id);
    if (!d)
        return std::nullopt;
    d->window_group = fd.window_group;
    d->live_fps     = fd.live_fps;
    fd.live_doc     = d->doc;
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
    fd.live_doc     = std::move(document.doc);
    fd.from_app     = true;
    fd.window_group = document.window_group;
    fd.live_fps     = document.live_fps;
    fd.axes.clear();
    fd.series.clear();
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
    if (!ipc::update_figure(*fd.live, fd.live_doc, doc))
    {
        SPECTRA_LOG_WARN("daemon",
                         "figure {}: the app's properties do not apply to its figure",
                         figure_id);
        return false;
    }
    fd.live_doc = std::move(doc);
    bump_revision();
    return true;
}

bool FigureModel::store_document_samples(uint64_t figure_id, ipc::FigureSamples samples)
{
    std::lock_guard lock(mu_);
    auto            it = figures_.find(figure_id);
    if (it == figures_.end() || !it->second.from_app || !it->second.live)
        return false;
    if (!ipc::apply_figure_samples(*it->second.live, samples))
        return false;
    bump_revision();
    return true;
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
        if (it == figures_.end())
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
    return it == figures_.end() ? nullptr : ensure_live(it->second);
}

std::vector<FigureModel::WindowUpdate> FigureModel::window_updates(
    const ipc::StateDiffPayload&         diff,
    ipc::SessionId                       sid,
    ipc::StateDiffPayload&               rest,
    const std::function<bool(uint64_t)>& shown)
{
    std::lock_guard lock(mu_);

    // What changed per figure, in the order the figures first appear.
    struct Change
    {
        uint64_t                        figure_id = 0;
        bool                            rebuild   = false;   // structure: the whole document
        bool                            touched   = false;   // properties may have changed
        std::vector<uint32_t>           samples;             // document indices of replaced data
        std::vector<ipc::FigureSamples> appends;             // appended points, in order
    };
    std::vector<Change> changes;
    auto                change_of = [&](uint64_t id) -> Change&
    {
        for (auto& c : changes)
            if (c.figure_id == id)
                return c;
        changes.emplace_back();
        changes.back().figure_id = id;
        return changes.back();
    };

    for (const auto& op : diff.ops)
    {
        auto it = figures_.find(op.figure_id);
        if (outside_document(op.type) || it == figures_.end())
        {
            rest.ops.push_back(op);
            continue;
        }
        FigureData& fd = it->second;
        if (fd.from_app)
            continue;   // other clients' requests do not reach an app's figure
        if (!shown(op.figure_id))
        {
            fd.live.reset();   // built again when a window asks for it
            continue;
        }
        Change& c = change_of(op.figure_id);
        if (c.rebuild || !fd.live)
        {
            c.rebuild = true;   // built from the (already changed) state below
            continue;
        }
        if (changes_structure(op.type))
        {
            c.rebuild = true;
            continue;
        }

        // The axes and series layout the op's indices refer to (no samples).
        ipc::SnapshotFigureState layout;
        layout.axes = fd.axes;
        layout.series.reserve(fd.series.size());
        for (const auto& s : fd.series)
        {
            ipc::SnapshotSeriesState l;
            l.type       = s.type;
            l.axes_index = s.axes_index;
            layout.series.push_back(std::move(l));
        }

        Figure& live = *fd.live;
        if (op.type == ipc::DiffOp::Type::APPEND_SERIES_DATA)
        {
            agent::LiveSeriesIndex where;
            if (!agent::locate_live_series(layout, op.series_index, where))
                continue;   // a series no window builds
            auto* ax = agent::live_axes_at(live, where.axes_index, &layout);
            if (!ax || where.series_index >= ax->series().size())
                continue;
            Series*    target = ax->series_mut()[where.series_index].get();
            const auto all    = ipc::figure_series(live);
            const auto pos    = std::find(all.begin(), all.end(), target);
            if (pos == all.end())
                continue;
            const auto index = static_cast<uint32_t>(pos - all.begin());
            const auto keep  = static_cast<uint32_t>(op.f3);
            c.touched        = true;

            // A line, or a scatter without a rolling window: append the new
            // points here and in the windows.
            auto* line    = dynamic_cast<LineSeries*>(target);
            auto* scatter = dynamic_cast<ScatterSeries*>(target);
            if ((line || (scatter && keep == 0)) && op.data.size() % 2 == 0
                && target->x_offset() == op.f1 && target->y_offset() == op.f2)
            {
                std::vector<float> xs(op.data.size() / 2);
                std::vector<float> ys(xs.size());
                for (size_t i = 0; i < xs.size(); ++i)
                {
                    xs[i] = op.data[2 * i];
                    ys[i] = op.data[2 * i + 1];
                    target->append(xs[i], ys[i]);
                }
                if (keep > 0 && line)
                    line->trim_to_max_points(keep);
                const size_t count  = line ? line->point_count() : scatter->point_count();
                auto         blocks = ipc::appended_samples(*target, index, xs, ys, keep);
                if (count == static_cast<size_t>(op.f4) && !blocks.empty())
                {
                    for (auto& b : blocks)
                        c.appends.push_back(std::move(b));
                    continue;
                }
            }
            // Otherwise the series' data goes whole, from the model's state.
            const auto& ss  = fd.series[op.series_index];
            ipc::DiffOp set = op;
            set.type        = ipc::DiffOp::Type::SET_SERIES_DATA;
            set.data        = ss.data;
            set.f1          = ss.x_origin;
            set.f2          = ss.y_origin;
            agent::apply_diff_op_to_figure(live, set, &where, &layout);
            if (std::find(c.samples.begin(), c.samples.end(), index) == c.samples.end())
                c.samples.push_back(index);
            continue;
        }
        if (agent::is_annotation_op(op.type))
        {
            auto* ax = dynamic_cast<Axes*>(agent::live_axes_at(live, op.axes_index, &layout));
            if (!ax || op.axes_index >= fd.axes.size())
            {
                c.rebuild = true;
                continue;
            }
            agent::sync_live_annotations(*ax, fd.axes[op.axes_index].annotations);
            c.touched = true;
            continue;
        }
        if (!agent::is_series_property_op(op.type))
        {
            agent::apply_diff_op_to_figure(live, op, nullptr, &layout);
            c.touched = true;
            continue;
        }

        agent::LiveSeriesIndex where;
        if (!agent::locate_live_series(layout, op.series_index, where))
            continue;   // a series no window builds
        if (op.type == ipc::DiffOp::Type::SET_SERIES_DATA
            && is_stats_series_type(fd.series[op.series_index].type))
        {
            c.rebuild = true;   // stats series are built from their source data
            continue;
        }
        agent::apply_diff_op_to_figure(live, op, &where, &layout);
        c.touched = true;
        if (op.type != ipc::DiffOp::Type::SET_SERIES_DATA)
            continue;

        // The series' place in the document (axes by axes).
        auto* ax = agent::live_axes_at(live, where.axes_index, &layout);
        if (!ax || where.series_index >= ax->series().size())
            continue;
        const Series* target = ax->series()[where.series_index].get();
        const auto    all    = ipc::figure_series(live);
        const auto    pos    = std::find(all.begin(), all.end(), target);
        if (pos == all.end())
            continue;
        const auto index = static_cast<uint32_t>(pos - all.begin());
        if (std::find(c.samples.begin(), c.samples.end(), index) == c.samples.end())
            c.samples.push_back(index);
    }

    std::vector<WindowUpdate> out;
    for (const Change& c : changes)
    {
        FigureData&  fd = figures_.at(c.figure_id);
        WindowUpdate u;
        u.figure_id = c.figure_id;
        if (c.rebuild)
        {
            fd.live.reset();
            if (auto d = capture(fd))
                u.messages = ipc::document_messages(*d, sid, 0, revision_);
            else
                SPECTRA_LOG_WARN("daemon", "figure {} does not fit in a document", fd.id);
        }
        else
        {
            std::vector<uint8_t> doc = ipc::encode_figure_doc(*fd.live);
            if (doc != fd.live_doc)
            {
                ipc::FigureDocument d;
                d.figure_id    = fd.id;
                d.window_group = fd.window_group;
                d.live_fps     = fd.live_fps;
                d.doc          = doc;
                u.messages.push_back(ipc::properties_message(d, sid, 0, revision_));
                fd.live_doc = std::move(doc);
            }
            const auto all = ipc::figure_series(*fd.live);
            for (uint32_t index : c.samples)
            {
                if (index >= all.size())
                    continue;
                for (const auto& block : ipc::series_samples(*all[index], index))
                    u.messages.push_back(ipc::samples_message(fd.id, block, sid, 0));
            }
            // Appends to a series whose samples went whole are in them.
            for (const auto& block : c.appends)
                if (std::find(c.samples.begin(), c.samples.end(), block.series_index)
                    == c.samples.end())
                    u.messages.push_back(ipc::samples_message(fd.id, block, sid, 0));
        }
        if (!u.messages.empty())
            out.push_back(std::move(u));
    }
    return out;
}

}   // namespace spectra::daemon
