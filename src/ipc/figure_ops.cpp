// Structure changes by node ID (see figure_ops.hpp).

#include "ipc/figure_ops.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>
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
            bool   found = false;
            size_t index = 0;
            for (size_t i = 0; op.series != 0 && i < value->series.size(); ++i)
            {
                if (value->series[i] && value->series[i]->id == op.series)
                {
                    found = true;
                    index = i;
                    break;
                }
            }
            if (!found)
                return fail(error, "no series has ID " + std::to_string(op.series));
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
        // Create: the ID, the axes, the entry and the samples, then the place.
        bool taken = op.series == 0;
        for (const auto& e : value->series)
            taken = taken || (e && e->id == op.series);
        for (const auto& e : value->axes)
            taken = taken || (e && e->id == op.series);
        if (taken)
            return fail(error, "ID " + std::to_string(op.series) + " is taken");
        size_t a        = 0;
        bool   has_axes = false;
        if (op.axes != 0)
            for (size_t i = 0; i < value->axes.size(); ++i)
                if (value->axes[i] && value->axes[i]->id == op.axes)
                {
                    a        = i;
                    has_axes = true;
                    break;
                }
        if (!has_axes)
            return fail(error, "no axes has ID " + std::to_string(op.axes));
        auto entry = doc::decode<doc::fb::SeriesEntryT>(op.entry);
        if (!entry)
            return fail(error, "the entry does not verify");
        if (!doc::new_document_series(*entry))
            return fail(error, "a series kind this build does not know");
        for (size_t k = 0; k < op.samples.size(); ++k)
            if (!doc::verify_samples(op.samples[k]))
                return fail(error, "samples " + std::to_string(k) + " do not verify");
        entry->id   = op.series;
        entry->axes = static_cast<uint32_t>(a);
        std::vector<size_t> places;
        for (size_t i = 0; i < value->series.size(); ++i)
            if (value->series[i] && value->series[i]->axes == a)
                places.push_back(i);
        size_t pos;
        if (static_cast<size_t>(op.index) < places.size())
            pos = places[op.index];
        else if (!places.empty())
            pos = places.back() + 1;
        else
        {
            pos = value->series.size();
            for (size_t i = 0; i < value->series.size(); ++i)
                if (value->series[i] && value->series[i]->axes > a)
                {
                    pos = i;
                    break;
                }
        }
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

}   // namespace spectra::ipc