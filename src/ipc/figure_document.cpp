// A figure as protocol messages (see figure_document.hpp).

#include "ipc/figure_document.hpp"

#include <algorithm>
#include <limits>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <utility>

#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"

namespace spectra::ipc
{

namespace
{

Message make_message(MessageType type, SessionId sid, WindowId wid, std::vector<uint8_t> payload)
{
    Message m;
    m.header.type        = type;
    m.header.session_id  = sid;
    m.header.window_id   = wid;
    m.payload            = std::move(payload);
    m.header.payload_len = static_cast<uint32_t>(m.payload.size());
    return m;
}

Message document_message(const FigureDocument&           d,
                         bool                            full,
                         SessionId                       sid,
                         WindowId                        wid,
                         Revision                        revision,
                         const std::span<const int32_t>* series_from = nullptr)
{
    StateDocumentPayload p;
    p.figure_id    = d.figure_id;
    p.revision     = revision;
    p.window_group = d.window_group;
    p.live_fps     = d.live_fps;
    p.full         = full;
    p.doc          = d.doc;
    if (series_from)
    {
        p.keep_samples = true;
        p.series_from.assign(series_from->begin(), series_from->end());
    }
    return make_message(MessageType::STATE_DOCUMENT, sid, wid, encode_state_document(p));
}

// The series of @p figure in FigureDoc.series order, writable.
Series* series_at(Figure& figure, uint32_t index)
{
    const auto all = doc::document_series(figure);
    return index < all.size() ? const_cast<Series*>(all[index]) : nullptr;
}

}   // namespace

std::vector<uint8_t> encode_figure_doc(const Figure& figure)
{
    return doc::encode(doc::capture_document(figure));
}

std::vector<const Series*> figure_series(const Figure& figure)
{
    return doc::document_series(figure);
}

std::vector<FigureSamples> series_samples(const Series& series, uint32_t index)
{
    size_t points = 0;   // of a line or scatter with as many x as y samples
    if (const auto* line = dynamic_cast<const LineSeries*>(&series))
        points = x_samples(*line).size() == y_samples(*line).size() ? line->point_count() : 0;
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
        points =
            x_samples(*scatter).size() == y_samples(*scatter).size() ? scatter->point_count() : 0;

    auto                       buffers = points > DOCUMENT_POINT_BLOCK
                                             ? doc::encode_point_blocks(series, DOCUMENT_POINT_BLOCK)
                                             : doc::encode_samples(series, DOCUMENT_SAMPLE_BLOCK);
    std::vector<FigureSamples> out;
    out.reserve(buffers.size());
    for (size_t b = 0; b < buffers.size(); ++b)
    {
        if (buffers[b].size() + 1024 > MAX_PAYLOAD_SIZE)
        {
            SPECTRA_LOG_ERROR("ipc",
                              "series {} has {} bytes of samples, more than a message holds",
                              index,
                              buffers[b].size());
            return {};
        }
        out.push_back({index, b > 0, std::move(buffers[b])});
    }
    return out;
}

std::optional<FigureDocument> capture_figure_document(const Figure& figure, uint64_t figure_id)
{
    FigureDocument d;
    d.figure_id = figure_id;
    d.doc       = encode_figure_doc(figure);
    uint32_t i  = 0;
    for (const Series* s : doc::document_series(figure))
    {
        auto blocks = series_samples(*s, i++);
        if (blocks.empty())
            return std::nullopt;
        for (auto& b : blocks)
            d.samples.push_back(std::move(b));
    }
    return d;
}

bool same_document_structure(std::span<const uint8_t> a, std::span<const uint8_t> b)
{
    // Read in place: unpacking two documents of a few hundred series costs
    // more than publishing the property change that asks.
    auto root = [](std::span<const uint8_t> bytes) -> const doc::fb::FigureDoc*
    {
        flatbuffers::Verifier verifier(bytes.data(), bytes.size());
        if (!verifier.VerifyBuffer<doc::fb::FigureDoc>(nullptr))
            return nullptr;
        return flatbuffers::GetRoot<doc::fb::FigureDoc>(bytes.data());
    };
    auto same_text = [](const flatbuffers::String* p, const flatbuffers::String* q)
    {
        return (p ? p->string_view() : std::string_view{})
               == (q ? q->string_view() : std::string_view{});
    };
    const auto* x = root(a);
    const auto* y = root(b);
    if (!x || !y || x->grid_rows() != y->grid_rows() || x->grid_cols() != y->grid_cols())
        return false;
    const auto* xa = x->axes();
    const auto* ya = y->axes();
    const auto  na = xa ? xa->size() : 0u;
    if (na != (ya ? ya->size() : 0u))
        return false;
    for (flatbuffers::uoffset_t i = 0; i < na; ++i)
    {
        const auto* p = xa->Get(i);
        const auto* q = ya->Get(i);
        if (!p || !q || p->id() != q->id() || p->cell() != q->cell() || p->twin_of() != q->twin_of()
            || p->axes_type() != q->axes_type())
            return false;
    }
    const auto* xs = x->series();
    const auto* ys = y->series();
    const auto  ns = xs ? xs->size() : 0u;
    if (ns != (ys ? ys->size() : 0u))
        return false;
    for (flatbuffers::uoffset_t i = 0; i < ns; ++i)
    {
        const auto* p = xs->Get(i);
        const auto* q = ys->Get(i);
        if (!p || !q || p->id() != q->id() || p->axes() != q->axes()
            || p->kind_type() != q->kind_type() || !same_text(p->plugin_type(), q->plugin_type()))
            return false;
    }
    return true;
}

bool update_figure(Figure& figure, std::span<const uint8_t> previous, std::span<const uint8_t> next)
{
    const auto prev = doc::decode<doc::fb::FigureDocT>(previous);
    const auto nxt  = doc::decode<doc::fb::FigureDocT>(next);
    return prev && nxt && doc::update_document(*prev, *nxt, figure);
}

namespace
{

// Appends the points of samples buffer @p bytes to @p series, then keeps the
// newest @p keep (0 = all).
bool append_points(Series& series, std::span<const uint8_t> bytes, uint32_t keep)
{
    if (!doc::append_points(bytes, series))
        return false;
    if (keep > 0)
        series.trim_to_max_points(keep);
    return true;
}

template <class T>
std::vector<FigureSamples> appended_as(uint32_t                index,
                                       const data::SampleView& xs,
                                       const data::SampleView& ys,
                                       uint32_t                keep_points)
{
    using Stored = detail::StoredSamples;
    T                   scratch;
    std::vector<double> x(xs.size()), y(ys.size());
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = xs[i];
    for (size_t i = 0; i < y.size(); ++i)
        y[i] = ys[i];
    Stored::set(scratch, {.floats = {}, .doubles = x}, {.floats = {}, .doubles = y});
    auto out = series_samples(scratch, index);
    for (auto& s : out)
    {
        s.append      = true;
        s.keep_points = keep_points;
    }
    return out;
}

}   // namespace

std::vector<FigureSamples> appended_samples(const Series&           like,
                                            uint32_t                index,
                                            const data::SampleView& xs,
                                            const data::SampleView& ys,
                                            uint32_t                keep_points)
{
    if (dynamic_cast<const LineSeries*>(&like))
        return appended_as<LineSeries>(index, xs, ys, keep_points);
    if (dynamic_cast<const ScatterSeries*>(&like))
        return appended_as<ScatterSeries>(index, xs, ys, keep_points);
    return {};
}

std::vector<FigureSamples> newest_samples(const Series& s,
                                          uint32_t      index,
                                          size_t        points,
                                          uint32_t      keep)
{
    const auto newest_3d = [&](size_t count) -> std::vector<FigureSamples>
    {
        if (points == 0 || points > count)
            return {};
        auto bytes = doc::encode_points(s, count - points, points);
        if (bytes.empty() || bytes.size() + 1024 > MAX_PAYLOAD_SIZE)
            return {};
        std::vector<FigureSamples> out(1);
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
    return appended_samples(s, index, xs.subview(from, points), ys.subview(from, points), keep);
}

SentSamples::SentSamples(const Series& s)
    : x_offset(detail::StoredSamples::source_x_offset(s)), y_offset(s.y_offset())
{
    StreamPosition at;
    size_t         points = 0;
    if (auto* line = dynamic_cast<const LineSeries*>(&s))
    {
        at     = stream_position(*line);
        points = line->point_count();
    }
    // The colours of points are not appended.
    else if (auto* sc = dynamic_cast<const ScatterSeries*>(&s);
             sc && sc->color_values_data().empty())
    {
        at     = stream_position(*sc);
        points = sc->point_count();
    }
    edition = at.edition;
    first   = at.first;
    end     = at.first + points;
}

std::vector<FigureSamples> changed_samples(const Series& s, uint32_t index, SentSamples& sent)
{
    const SentSamples was    = std::exchange(sent, SentSamples(s));
    const bool        stream = was.edition != 0 && was.edition == sent.edition
                        && was.x_offset == sent.x_offset && was.y_offset == sent.y_offset
                        && was.first <= sent.first && sent.first <= was.end;
    const size_t points = sent.end - sent.first;
    if (stream && was.first == sent.first && was.end == sent.end)
        return {};
    if (stream && sent.end > was.end && points <= std::numeric_limits<uint32_t>::max())
    {
        const auto keep = was.first == sent.first ? 0u : static_cast<uint32_t>(points);
        if (auto tail = newest_samples(s, index, sent.end - was.end, keep); !tail.empty())
            return tail;
    }
    return series_samples(s, index);
}

// The one way both a live figure and one built from a document take samples.
bool take_new_data(Figure& figure)
{
    bool any = false;
    for (const Series* s : figure_series(figure))
    {
        if (s->is_thread_safe())
            const_cast<Series*>(s)->commit_pending();
        any = any || s->is_dirty();
    }
    return any;
}

bool apply_series_samples(Series& series, const FigureSamples& s)
{
    // Points appended to a line or scatter series, 2D or 3D (a chunked line
    // appends every buffer itself).
    if (s.append && !dynamic_cast<ChunkedLineSeries*>(&series))
    {
        if (dynamic_cast<LineSeries*>(&series) || dynamic_cast<ScatterSeries*>(&series)
            || dynamic_cast<LineSeries3D*>(&series) || dynamic_cast<ScatterSeries3D*>(&series))
            return append_points(series, s.data, s.keep_points);
    }
    // A chunked line's buffers append: replacing starts from nothing.
    if (!s.append)
        if (auto* chunked = dynamic_cast<ChunkedLineSeries*>(&series))
            chunked->set_data({}, {});
    return doc::apply_samples(s.data, series);
}

namespace
{

// The buffers of a line or scatter series folded into one buffer, or empty
// when they are not (a chunked line, a type that does not trim, too big).
template <class T>
std::vector<uint8_t> folded(std::span<const FigureSamples* const> buffers)
{
    T series;
    for (const FigureSamples* s : buffers)
        if (!apply_series_samples(series, *s))
            return {};
    auto out = doc::encode_samples(series);
    return out.size() == 1 ? std::move(out[0]) : std::vector<uint8_t>{};
}

}   // namespace

void FigureDocument::store(FigureSamples s)
{
    const uint32_t index = s.series_index;
    if (!s.append)
        std::erase_if(samples, [&](const FigureSamples& o) { return o.series_index == index; });
    samples.push_back(std::move(s));
    if (!samples.back().append)
        return;

    // A stream appends forever: once the appended buffers of a line or
    // scatter series outgrow its first buffer, fold them into one.  The
    // series' copy then grows (or rolls) by doubling, not by a buffer per
    // append.
    std::vector<const FigureSamples*> mine;
    size_t                            appended = 0;
    for (const FigureSamples& o : samples)
        if (o.series_index == index)
        {
            mine.push_back(&o);
            if (o.append)
                appended += o.data.size();
        }
    constexpr size_t MIN_FOLD_BYTES = size_t{64} << 10;
    if (mine.size() < 2 || mine.front()->append
        || appended < std::max(mine.front()->data.size(), MIN_FOLD_BYTES))
        return;
    auto one = folded<LineSeries>(mine);
    if (one.empty())
        one = folded<ScatterSeries>(mine);
    if (one.empty())
        one = folded<LineSeries3D>(mine);
    if (one.empty())
        one = folded<ScatterSeries3D>(mine);
    if (one.empty())
        return;   // a chunked line, or samples that do not fold
    std::erase_if(samples, [&](const FigureSamples& o) { return o.series_index == index; });
    FigureSamples base;
    base.series_index = index;
    base.data         = std::move(one);
    samples.push_back(std::move(base));
}

bool apply_figure_samples(Figure& figure, const FigureSamples& s)
{
    Series* series = series_at(figure, s.series_index);
    return series && apply_series_samples(*series, s);
}

std::unique_ptr<Figure> build_figure(const FigureDocument& d)
{
    const auto state = doc::decode<doc::fb::FigureDocT>(d.doc);
    if (!state)
        return nullptr;
    auto       figure = std::make_unique<Figure>();
    const auto series = doc::build_document(*state, *figure);
    if (!series)
        return nullptr;
    for (const FigureSamples& s : d.samples)
    {
        if (s.series_index >= series->size())
            return nullptr;
        Series* target = (*series)[s.series_index];
        if (!target)
            continue;   // a series type this build does not know
        if (!apply_series_samples(*target, s))
            return nullptr;
    }
    doc::finish_document(*state, *series);
    return figure;
}

namespace
{
std::vector<Message> full_messages(const FigureDocument&           d,
                                   SessionId                       sid,
                                   WindowId                        wid,
                                   Revision                        revision,
                                   const std::span<const int32_t>* series_from)
{
    std::vector<Message> out;
    out.reserve(d.samples.size() + 2);
    out.push_back(document_message(d, true, sid, wid, revision, series_from));
    for (const FigureSamples& s : d.samples)
        out.push_back(samples_message(d.figure_id, s, sid, wid));
    out.push_back(make_message(MessageType::STATE_DOCUMENT_END,
                               sid,
                               wid,
                               encode_state_document_end({d.figure_id})));
    return out;
}
}   // namespace

std::vector<Message> document_messages(const FigureDocument& d,
                                       SessionId             sid,
                                       WindowId              wid,
                                       Revision              revision)
{
    return full_messages(d, sid, wid, revision, nullptr);
}

std::vector<Message> restructure_messages(const FigureDocument&    d,
                                          std::span<const int32_t> series_from,
                                          SessionId                sid,
                                          WindowId                 wid,
                                          Revision                 revision)
{
    return full_messages(d, sid, wid, revision, &series_from);
}

bool keep_samples(FigureDocument&          previous,
                  FigureDocument&          next,
                  std::span<const int32_t> series_from)
{
    const auto old_doc = doc::decode<doc::fb::FigureDocT>(previous.doc);
    const auto new_doc = doc::decode<doc::fb::FigureDocT>(next.doc);
    if (!old_doc || !new_doc || series_from.size() != new_doc->series.size())
        return false;
    // Old index -> new index.
    std::vector<int64_t> to(old_doc->series.size(), -1);
    for (size_t i = 0; i < series_from.size(); ++i)
    {
        const int32_t k = series_from[i];
        if (k < -1 || k >= static_cast<int64_t>(to.size()) || (k >= 0 && to[size_t(k)] >= 0))
            return false;
        if (k >= 0)
            to[size_t(k)] = static_cast<int64_t>(i);
    }
    std::vector<FigureSamples> brought = std::move(next.samples);
    next.samples.clear();
    // The kept buffers in the order the receiver had them (a series' first
    // buffer replaces, the others append).
    for (FigureSamples& s : previous.samples)
        if (s.series_index < to.size() && to[s.series_index] >= 0)
        {
            s.series_index = static_cast<uint32_t>(to[s.series_index]);
            next.samples.push_back(std::move(s));
        }
    previous.samples.clear();
    for (FigureSamples& s : brought)
        next.store(std::move(s));
    return true;
}

Message properties_message(const FigureDocument& d, SessionId sid, WindowId wid, Revision revision)
{
    return document_message(d, false, sid, wid, revision);
}

Message samples_message(uint64_t figure_id, const FigureSamples& s, SessionId sid, WindowId wid)
{
    StateSamplesPayload p;
    p.figure_id    = figure_id;
    p.series_index = s.series_index;
    p.append       = s.append;
    p.keep_points  = s.keep_points;
    p.data         = s.data.bytes();
    return make_message(MessageType::STATE_SAMPLES, sid, wid, encode_state_samples(p));
}

bool DocumentReceiver::handles(MessageType type)
{
    return type == MessageType::STATE_DOCUMENT || type == MessageType::STATE_SAMPLES
           || type == MessageType::STATE_DOCUMENT_END;
}

std::optional<DocumentReceiver::Event> DocumentReceiver::receive(const Message& msg)
{
    switch (msg.header.type)
    {
        case MessageType::STATE_DOCUMENT:
        {
            auto p = decode_state_document(msg.payload);
            if (!p || !doc::decode<doc::fb::FigureDocT>(p->doc))
            {
                SPECTRA_LOG_WARN("ipc", "STATE_DOCUMENT does not verify; ignored");
                return std::nullopt;
            }
            FigureDocument d;
            d.figure_id    = p->figure_id;
            d.window_group = p->window_group;
            d.live_fps     = p->live_fps;
            d.doc          = std::move(p->doc);
            if (p->full)
            {
                Pending pending{std::move(d), p->revision, std::nullopt};
                if (p->keep_samples)
                    pending.series_from = std::move(p->series_from);
                pending_[pending.document.figure_id] = std::move(pending);
                return std::nullopt;
            }
            Event e;
            e.kind     = Event::Kind::Properties;
            e.revision = p->revision;
            e.document = std::move(d);
            return e;
        }
        case MessageType::STATE_SAMPLES:
        {
            auto p = decode_state_samples(msg.payload);
            if (!p || !doc::verify_samples(p->data))
            {
                SPECTRA_LOG_WARN("ipc", "STATE_SAMPLES does not verify; ignored");
                return std::nullopt;
            }
            FigureSamples s{p->series_index, p->append, std::move(p->data), p->keep_points};
            if (auto it = pending_.find(p->figure_id); it != pending_.end())
            {
                it->second.document.store(std::move(s));
                return std::nullopt;
            }
            Event e;
            e.kind               = Event::Kind::Samples;
            e.document.figure_id = p->figure_id;
            e.samples            = std::move(s);
            return e;
        }
        case MessageType::STATE_DOCUMENT_END:
        {
            auto p = decode_state_document_end(msg.payload);
            if (!p)
                return std::nullopt;
            auto it = pending_.find(p->figure_id);
            if (it == pending_.end())
                return std::nullopt;
            Event e;
            e.kind        = Event::Kind::Full;
            e.revision    = it->second.revision;
            e.document    = std::move(it->second.document);
            e.series_from = std::move(it->second.series_from);
            pending_.erase(it);
            return e;
        }
        default:
            return std::nullopt;
    }
}

}   // namespace spectra::ipc
