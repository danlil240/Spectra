// A figure as protocol messages (see figure_document.hpp).

#include "ipc/figure_document.hpp"

#include <algorithm>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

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

Message document_message(const FigureDocument& d,
                         bool                  full,
                         SessionId             sid,
                         WindowId              wid,
                         Revision              revision)
{
    StateDocumentPayload p;
    p.figure_id    = d.figure_id;
    p.revision     = revision;
    p.window_group = d.window_group;
    p.live_fps     = d.live_fps;
    p.full         = full;
    p.doc          = d.doc;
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
    auto                       buffers = doc::encode_samples(series, DOCUMENT_SAMPLE_BLOCK);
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
    const auto x = doc::decode<doc::fb::FigureDocT>(a);
    const auto y = doc::decode<doc::fb::FigureDocT>(b);
    return x && y && doc::same_structure(*x, *y);
}

bool update_figure(Figure& figure, std::span<const uint8_t> previous, std::span<const uint8_t> next)
{
    const auto prev = doc::decode<doc::fb::FigureDocT>(previous);
    const auto nxt  = doc::decode<doc::fb::FigureDocT>(next);
    return prev && nxt && doc::update_document(*prev, *nxt, figure);
}

namespace
{

// Appends the points of samples buffer @p bytes (a series of type T) to
// @p series, then keeps the newest @p keep (0 = all).
template <class T>
bool append_points(T& series, std::span<const uint8_t> bytes, uint32_t keep)
{
    T scratch;
    if (!doc::apply_samples(bytes, scratch))
        return false;
    const auto xs = scratch.x_data();
    const auto ys = scratch.y_data();
    for (size_t i = 0; i < xs.size() && i < ys.size(); ++i)
        series.append(xs[i], ys[i]);
    if (keep > 0 && series.trim_to_max_points(keep) == 0 && series.point_count() > keep)
        return false;   // a type that does not trim
    return true;
}

template <class T>
std::vector<FigureSamples> appended_as(uint32_t               index,
                                       std::span<const float> xs,
                                       std::span<const float> ys,
                                       uint32_t               keep_points)
{
    T scratch;
    scratch.set_x(xs);
    scratch.set_y(ys);
    auto out = series_samples(scratch, index);
    for (auto& s : out)
    {
        s.append      = true;
        s.keep_points = keep_points;
    }
    return out;
}

}   // namespace

std::vector<FigureSamples> appended_samples(const Series&          like,
                                            uint32_t               index,
                                            std::span<const float> xs,
                                            std::span<const float> ys,
                                            uint32_t               keep_points)
{
    if (dynamic_cast<const LineSeries*>(&like))
        return appended_as<LineSeries>(index, xs, ys, keep_points);
    if (dynamic_cast<const ScatterSeries*>(&like))
        return appended_as<ScatterSeries>(index, xs, ys, keep_points);
    return {};
}

namespace
{

// Gives @p series the samples @p s: the one way both a live figure and one
// built from a document take them.
bool apply_series_samples(Series& series, const FigureSamples& s)
{
    // Points appended to a line or scatter series (a chunked line appends
    // every buffer itself).
    if (s.append && !dynamic_cast<ChunkedLineSeries*>(&series))
    {
        if (auto* line = dynamic_cast<LineSeries*>(&series))
            return append_points(*line, s.data, s.keep_points);
        if (auto* scatter = dynamic_cast<ScatterSeries*>(&series))
            return append_points(*scatter, s.data, s.keep_points);
    }
    // A chunked line's buffers append: replacing starts from nothing.
    if (!s.append)
        if (auto* chunked = dynamic_cast<ChunkedLineSeries*>(&series))
            chunked->set_data({}, {});
    return doc::apply_samples(s.data, series);
}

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

std::vector<Message> document_messages(const FigureDocument& d,
                                       SessionId             sid,
                                       WindowId              wid,
                                       Revision              revision)
{
    std::vector<Message> out;
    out.reserve(d.samples.size() + 2);
    out.push_back(document_message(d, true, sid, wid, revision));
    for (const FigureSamples& s : d.samples)
        out.push_back(samples_message(d.figure_id, s, sid, wid));
    out.push_back(make_message(MessageType::STATE_DOCUMENT_END,
                               sid,
                               wid,
                               encode_state_document_end({d.figure_id})));
    return out;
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
    p.data         = s.data;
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
                pending_[d.figure_id] = {std::move(d), p->revision};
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
            e.kind     = Event::Kind::Full;
            e.revision = it->second.revision;
            e.document = std::move(it->second.document);
            pending_.erase(it);
            return e;
        }
        default:
            return std::nullopt;
    }
}

}   // namespace spectra::ipc
