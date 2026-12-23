// WindowFeed: the documents that bring a window's copy of a figure up to
// date (protocol 1.2).

#include "window_feed.hpp"

#include <algorithm>
#include <optional>
#include <span>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>

#include "../core/series_columns.hpp"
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

// The newest @p points points of a line or scatter series (2D or 3D), as STATE_SAMPLES
// blocks that append them; empty when the series has fewer (trimmed past
// them) or is of another type.
std::vector<ipc::FigureSamples> newest_points(const Series& s,
                                              uint32_t      index,
                                              size_t        points,
                                              uint32_t      keep)
{
    const auto newest_3d = [&](size_t count) -> std::vector<ipc::FigureSamples>
    {
        if (points == 0 || points > count)
            return {};
        auto bytes = doc::encode_points(s, count - points, points);
        if (bytes.empty() || bytes.size() + 1024 > ipc::MAX_PAYLOAD_SIZE)
            return {};
        std::vector<ipc::FigureSamples> out(1);
        out[0].series_index = index;
        out[0].append       = true;
        out[0].data         = std::move(bytes);
        out[0].keep_points  = keep;
        return out;
    };
    if (auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
        return newest_3d(l3->point_count());
    if (auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
        return newest_3d(s3->point_count());

    data::SampleView xs, ys;
    if (auto* line = dynamic_cast<const LineSeries*>(&s))
    {
        xs = x_samples(*line);
        ys = y_samples(*line);
    }
    else if (auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        xs = x_samples(*sc);
        ys = y_samples(*sc);
    }
    if (points == 0 || points > xs.size() || xs.size() != ys.size())
        return {};
    const size_t from = xs.size() - points;
    return ipc::appended_samples(s,
                                 index,
                                 xs.subview(from, points),
                                 ys.subview(from, points),
                                 keep);
}

}   // namespace

WindowFeed::WindowFeed(FigureStore& store) : store_(store)
{
    store_.set_observer(this);
}

WindowFeed::~WindowFeed()
{
    store_.set_observer(nullptr);
}

// --- FigureStore::Observer (the store's lock held) ---

void WindowFeed::figure_reset(uint64_t figure_id)
{
    sent_.erase(figure_id);
}

void WindowFeed::samples_replaced(uint64_t figure_id, uint64_t series)
{
    auto& list = sent_[figure_id].new_samples;
    if (std::find(list.begin(), list.end(), series) == list.end())
        list.push_back(series);
}

void WindowFeed::points_appended(uint64_t figure_id, uint64_t series, size_t points, uint32_t keep)
{
    auto& list = sent_[figure_id].appended;
    for (auto& a : list)
    {
        if (a.id == series)
        {
            // Points dropped in between do not come back with a wider window.
            if (a.keep != 0 && (keep == 0 || keep > a.keep))
                samples_replaced(figure_id, series);
            a.points += points;
            a.keep = keep;
            return;
        }
    }
    list.push_back({series, points, keep});
}

void WindowFeed::series_replaced(uint64_t figure_id, uint64_t from, uint64_t to)
{
    auto it = sent_.find(figure_id);
    if (it == sent_.end() || from == to)
        return;
    Sent& s = it->second;
    if (to == 0)
    {
        // Gone: its unsent samples go too.
        std::erase(s.new_samples, from);
        std::erase_if(s.appended, [from](const Sent::Appended& a) { return a.id == from; });
        return;
    }
    // The windows have it as it was (same node, same type): its unsent
    // samples follow it.
    std::replace(s.series.begin(), s.series.end(), from, to);
    std::replace(s.new_samples.begin(), s.new_samples.end(), from, to);
    for (auto& a : s.appended)
        if (a.id == from)
            a.id = to;
}

bool WindowFeed::ops_check(uint64_t figure_id, std::span<const ipc::SeriesOp> ops, std::string* why)
{
    auto it         = sent_.find(figure_id);
    checked_figure_ = 0;
    checked_doc_    = it == sent_.end() ? std::vector<uint8_t>{} : it->second.doc;
    if (!ipc::apply_ops(checked_doc_, nullptr, ops, why))
    {
        checked_doc_.clear();
        return false;
    }
    checked_figure_ = figure_id;
    return true;
}

void WindowFeed::ops_applied(uint64_t figure_id, const Figure& figure)
{
    if (checked_figure_ != figure_id)
        return;
    checked_figure_ = 0;
    // What the windows now have: the sent document, and its series by
    // instance id in document order.  The document, not the Figure, decides:
    // the Figure may hold changes the windows were not sent yet.
    Sent& s = sent_[figure_id];
    s.doc   = std::move(checked_doc_);
    if (const auto value = doc::decode<doc::fb::FigureDocT>(s.doc))
    {
        s.series.clear();
        for (const auto& entry : value->series)
        {
            uint64_t id = 0;
            if (entry)
                for (const Series* series : ipc::figure_series(figure))
                    if (series->node_id() == entry->id)
                        id = series->instance_id();
            s.series.push_back(id);
        }
    }
}

// --- Documents ---

ipc::FigureDocument WindowFeed::properties_of(const FigureView& f, std::vector<uint8_t> doc)
{
    ipc::FigureDocument d;
    d.figure_id    = f.id;
    d.window_group = f.window_group;
    d.live_fps     = f.live_fps;
    d.doc          = std::move(doc);
    return d;
}

std::optional<ipc::FigureDocument> WindowFeed::capture(const FigureView& f, Sent& sent)
{
    auto d = ipc::capture_figure_document(*f.figure, f.id);
    if (!d)
        return std::nullopt;
    d->window_group = f.window_group;
    d->live_fps     = f.live_fps;
    sent.doc        = d->doc;
    sent.series     = series_ids(*f.figure);
    sent.new_samples.clear();
    sent.appended.clear();
    return d;
}

std::optional<ipc::FigureDocument> WindowFeed::restructure(const FigureView&            f,
                                                           Sent&                        sent,
                                                           const std::vector<uint64_t>& ids,
                                                           std::vector<uint8_t>         doc,
                                                           std::vector<int32_t>&        from)
{
    const auto all = ipc::figure_series(*f.figure);
    from.assign(ids.size(), -1);
    ipc::FigureDocument d   = properties_of(f, std::move(doc));
    auto                add = [&](std::vector<ipc::FigureSamples> blocks)
    {
        for (auto& b : blocks)
            d.samples.push_back(std::move(b));
    };
    for (uint32_t i = 0; i < ids.size(); ++i)
    {
        const auto was      = std::find(sent.series.begin(), sent.series.end(), ids[i]);
        const bool replaced = std::find(sent.new_samples.begin(), sent.new_samples.end(), ids[i])
                              != sent.new_samples.end();
        const auto appended = std::find_if(sent.appended.begin(),
                                           sent.appended.end(),
                                           [&](const auto& a) { return a.id == ids[i]; });
        if (was != sent.series.end() && !replaced)
        {
            // The windows have its samples: at most its new points follow.
            from[i] = static_cast<int32_t>(was - sent.series.begin());
            if (appended == sent.appended.end())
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
    sent.doc    = d.doc;
    sent.series = ids;
    sent.new_samples.clear();
    sent.appended.clear();
    return d;
}

std::vector<ipc::FigureDocument> WindowFeed::documents(const std::vector<uint64_t>& figure_ids)
{
    std::vector<ipc::FigureDocument> out;
    store_.read(
        [&](const FigureStore::Reader& figures)
        {
            for (uint64_t id : figure_ids)
            {
                const auto f = figures.find(id);
                if (!f)
                    continue;
                if (auto d = capture(*f, sent_[id]))
                    out.push_back(std::move(*d));
                else
                    SPECTRA_LOG_WARN("daemon", "figure {} does not fit in a document", id);
            }
        });
    return out;
}

// --- Updates ---

std::vector<WindowFeed::Update> WindowFeed::window_updates(
    const ipc::StateDiffPayload&         diff,
    ipc::SessionId                       sid,
    ipc::StateDiffPayload&               rest,
    const std::function<bool(uint64_t)>& shown,
    std::span<const uint64_t>            also)
{
    const auto ids = changed_figures(diff, rest, also);
    return window_updates(ids, sid, shown);
}

std::vector<uint64_t> WindowFeed::changed_figures(const ipc::StateDiffPayload& diff,
                                                  ipc::StateDiffPayload&       rest,
                                                  std::span<const uint64_t>    also) const
{
    // The figures the ops changed (in their Figure already), in the order
    // they first appear, then those a request changed without an op.
    std::vector<uint64_t> changed;
    store_.read(
        [&](const FigureStore::Reader& figures)
        {
            for (const auto& op : diff.ops)
            {
                const auto f = figures.find(op.figure_id);
                if (outside_document(op.type) || !f)
                {
                    // APPEND_SERIES_DATA is the backend's own: never a STATE_DIFF op.
                    if (op.type != ipc::DiffOp::Type::APPEND_SERIES_DATA)
                        rest.ops.push_back(op);
                    continue;
                }
                if (f->from_app)
                    continue;   // other clients' requests do not reach an app's figure
                if (std::find(changed.begin(), changed.end(), op.figure_id) == changed.end())
                    changed.push_back(op.figure_id);
            }
            for (uint64_t id : also)
            {
                const auto f = figures.find(id);
                if (f && !f->from_app
                    && std::find(changed.begin(), changed.end(), id) == changed.end())
                    changed.push_back(id);
            }
        });
    return changed;
}

std::vector<WindowFeed::Update> WindowFeed::window_updates(
    std::span<const uint64_t>            figure_ids,
    ipc::SessionId                       sid,
    const std::function<bool(uint64_t)>& shown)
{
    std::vector<Update> out;
    store_.read(
        [&](const FigureStore::Reader& figures)
        {
            const ipc::Revision revision = figures.revision();
            for (uint64_t id : figure_ids)
            {
                const auto f = figures.find(id);
                if (!f || f->from_app)
                    continue;   // destroyed while its update waited, or an app's
                Sent& sent = sent_[id];
                if (!shown(id))
                {
                    // No window has it: one that shows it later asks for its
                    // document.
                    sent.new_samples.clear();
                    sent.appended.clear();
                    continue;
                }
                Update               u;
                std::vector<int32_t> from;
                u.figure_id                     = id;
                std::vector<uint8_t>        doc = ipc::encode_figure_doc(*f->figure);
                const std::vector<uint64_t> ids = series_ids(*f->figure);
                if (ids != sent.series || !ipc::same_document_structure(sent.doc, doc))
                {
                    // Axes or series added or removed: the document, which
                    // series keep the samples the windows have, and the
                    // samples of the new and changed ones.
                    if (auto d = restructure(*f, sent, ids, doc, from))
                        u.messages = ipc::restructure_messages(*d, from, sid, 0, revision);
                    else
                        SPECTRA_LOG_WARN("daemon", "figure {} does not fit in a document", id);
                    if (!u.messages.empty())
                        out.push_back(std::move(u));
                    continue;
                }

                if (doc != sent.doc)
                {
                    u.messages.push_back(
                        ipc::properties_message(properties_of(*f, doc), sid, 0, revision));
                    u.properties_first = true;
                    sent.doc           = std::move(doc);
                }
                const auto all      = ipc::figure_series(*f->figure);
                auto       index_of = [&](uint64_t series_id) -> std::optional<uint32_t>
                {
                    const auto pos = std::find(ids.begin(), ids.end(), series_id);
                    if (pos == ids.end())
                        return std::nullopt;
                    return static_cast<uint32_t>(pos - ids.begin());
                };
                // Series whose samples were replaced go whole.
                for (uint64_t series_id : sent.new_samples)
                    if (auto index = index_of(series_id))
                        for (const auto& block : ipc::series_samples(*all[*index], *index))
                            u.messages.push_back(ipc::samples_message(id, block, sid, 0));
                // Appended points, unless the series went whole.
                for (const auto& a : sent.appended)
                {
                    auto index = index_of(a.id);
                    if (!index
                        || std::find(sent.new_samples.begin(), sent.new_samples.end(), a.id)
                               != sent.new_samples.end())
                        continue;
                    auto blocks = newest_points(*all[*index], *index, a.points, a.keep);
                    if (blocks.empty())   // trimmed past the new points: the series whole
                        blocks = ipc::series_samples(*all[*index], *index);
                    for (const auto& block : blocks)
                        u.messages.push_back(ipc::samples_message(id, block, sid, 0));
                }
                sent.new_samples.clear();
                sent.appended.clear();
                if (!u.messages.empty())
                    out.push_back(std::move(u));
            }
        });
    return out;
}

bool WindowFeed::samples_waiting(uint64_t figure_id) const
{
    bool waiting = false;
    store_.read(
        [&](const FigureStore::Reader&)
        {
            auto it = sent_.find(figure_id);
            waiting = it != sent_.end() && !it->second.new_samples.empty();
        });
    return waiting;
}

}   // namespace spectra::daemon
