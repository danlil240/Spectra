#include "document_tracker.hpp"

#include <algorithm>
#include <cstring>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string_view>

namespace spectra
{

namespace
{

// FNV-1a, 64 bit.
class Hasher
{
   public:
    void bytes(const void* data, size_t n)
    {
        const auto* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < n; ++i)
        {
            h_ ^= p[i];
            h_ *= 1099511628211ULL;
        }
    }
    template <typename T>
    void value(const T& v)
    {
        bytes(&v, sizeof(T));
    }
    void str(std::string_view s)
    {
        value(s.size());
        bytes(s.data(), s.size());
    }
    uint64_t get() const { return h_; }

   private:
    uint64_t h_ = 1469598103934665603ULL;
};

void hash_series(Hasher& h, const Series& s)
{
    h.value(reinterpret_cast<uintptr_t>(&s));
    h.value(s.change_generation());
    h.str(s.label());
    h.value(s.visible());
    const PlotStyle& st = s.plot_style();
    h.value(static_cast<int>(st.line_style));
    h.value(static_cast<int>(st.marker_style));
    h.value(st.line_width);
    h.value(st.marker_size);
    h.value(st.opacity);
    h.value(s.auto_color_index());
    h.value(s.color_letter());
    // Theme-resolved colours change with the theme, explicit ones are the user's.
    if (!s.has_auto_color() && s.color_letter() == '\0')
    {
        const Color& c = s.color();
        h.value(c.r);
        h.value(c.g);
        h.value(c.b);
        h.value(c.a);
    }
}

void hash_axes(Hasher& h, const AxesBase& ax)
{
    h.value(reinterpret_cast<uintptr_t>(&ax));
    h.str(ax.get_title());
    h.value(ax.grid_enabled());
    if (const auto* a2 = dynamic_cast<const Axes*>(&ax))
    {
        h.str(a2->get_xlabel());
        h.str(a2->get_ylabel());
        h.value(a2->annotations().size());
    }
    else if (const auto* a3 = dynamic_cast<const Axes3D*>(&ax))
    {
        h.str(a3->get_xlabel());
        h.str(a3->get_ylabel());
        h.str(a3->get_zlabel());
    }
    h.value(ax.series().size());
    for (const auto& s : ax.series())
    {
        if (s)
            hash_series(h, *s);
    }
}

}   // namespace

uint64_t figure_fingerprint(const Figure& figure)
{
    Hasher h;
    h.value(figure.grid_rows());
    h.value(figure.grid_cols());
    h.value(figure.legend().visible);
    h.value(static_cast<int>(figure.legend().position));
    h.str(figure.tab_title());
    h.value(figure.axes().size());
    h.value(figure.all_axes().size());
    // Includes the right Y axes (twinx): their series, range and label are
    // saved too.  Which axes has one is part of the document.
    figure.for_each_axes([&h](const AxesBase* ax) { hash_axes(h, *ax); });
    for (const auto& ax : figure.axes())
        h.value(ax && ax->twin() ? 1 : 0);
    return h.get();
}

bool DocumentTracker::detect(const Snapshot& now)
{
    if (!initialized_)
    {
        mark_saved(now);
        return false;
    }

    // A part is modified while it differs from its saved state, so undoing
    // back to that state clears the mark again (S2-32).
    auto check = [](Entry& e, uint64_t fp)
    {
        if (e.baseline == fp)
            return false;
        e.baseline = fp;
        e.modified = fp != e.saved;
        return true;   // newly changed, changing on, or back to saved
    };
    bool changed = false;
    for (const auto& [id, fp] : now.figures)
    {
        auto it = figures_.find(id);
        if (it == figures_.end())
        {
            // A figure that appeared since the last check (structure tracks it).
            figures_[id] = Entry{fp, fp, false, true};
            continue;
        }
        changed = check(it->second, fp) || changed;
    }
    changed = check(structure_, now.structure) || changed;
    return changed;
}

void DocumentTracker::absorb(const Snapshot& now)
{
    if (!initialized_)
    {
        mark_saved(now);
        return;
    }
    // A modified part keeps its saved state, so it stays modified, but the
    // program's change is not reported by the next detect().
    auto fold = [](Entry& e, uint64_t fp)
    {
        e.baseline = fp;
        if (!e.modified)
            e.saved = fp;
    };
    std::unordered_map<FigureId, Entry> next;
    next.reserve(now.figures.size());
    for (const auto& [id, fp] : now.figures)
    {
        auto it = figures_.find(id);
        if (it == figures_.end())
        {
            next[id] = Entry{fp, fp, false};
            continue;
        }
        next[id] = it->second;
        fold(next[id], fp);
    }
    figures_ = std::move(next);
    fold(structure_, now.structure);
}

void DocumentTracker::mark_saved(const Snapshot& now)
{
    figures_.clear();
    saved_ids_.clear();
    for (const auto& [id, fp] : now.figures)
    {
        figures_[id] = Entry{fp, fp, false};
        saved_ids_.push_back(id);
    }
    structure_   = Entry{now.structure, now.structure, false};
    initialized_ = true;
    forced_      = false;
}

bool DocumentTracker::is_modified() const
{
    if (forced_ || structure_.modified)
        return true;
    for (const auto& [id, e] : figures_)
    {
        if (e.modified || e.unfiled)
            return true;
    }
    return false;
}

bool DocumentTracker::is_figure_modified(FigureId id) const
{
    auto it = figures_.find(id);
    if (it == figures_.end())
        return false;
    // A document-wide mark (restored autosave, merged open) cannot say which
    // figure changed: treat every figure as modified so closing one prompts.
    return forced_ || it->second.modified || it->second.unfiled;
}

size_t DocumentTracker::modified_figure_count() const
{
    size_t n = 0;
    for (const auto& [id, e] : figures_)
        n += (e.modified || e.unfiled) ? 1 : 0;
    return n;
}

bool DocumentTracker::was_saved(FigureId id) const
{
    return std::find(saved_ids_.begin(), saved_ids_.end(), id) != saved_ids_.end();
}

DocumentTracker::Entry DocumentTracker::take_figure(FigureId id)
{
    auto it = figures_.find(id);
    if (it == figures_.end())
        return {};
    const Entry entry = it->second;
    figures_.erase(it);
    return entry;
}

void DocumentTracker::put_figure(FigureId id, const Entry& entry, const Snapshot& now)
{
    // A window that was just made has no baseline yet; without one the next
    // check would call everything saved.
    if (!initialized_)
        mark_saved(now);
    figures_[id] = entry;
}

}   // namespace spectra
