#include "ui/data/axis_link_state.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <spectra/figure.hpp>

#include "core/json_key.hpp"
#include "ui/data/axis_link.hpp"

namespace spectra
{

namespace
{

constexpr const char* FIGURE_AXES_KEY = "figure_axes";

// "figure_axes": per figure the number of 2D and of 3D positions.  Empty when
// the state has none (written by 0.8 or older).
std::vector<size_t> read_figure_axes(const std::string& state)
{
    std::vector<size_t> out;
    const size_t        key = json_find_key(state, FIGURE_AXES_KEY);
    if (key == std::string::npos)
        return out;
    const size_t open  = state.find('[', key);
    const size_t close = state.find(']', key);
    if (open == std::string::npos || close == std::string::npos || close < open)
        return out;
    const char* p   = state.c_str() + open + 1;
    const char* end = state.c_str() + close;
    while (p < end)
    {
        char*      next = nullptr;
        const long n    = std::strtol(p, &next, 10);
        if (next == p || n < 0)
            return {};
        out.push_back(static_cast<size_t>(n));
        p = next;
        while (p < end && (*p == ',' || *p == ' '))
            ++p;
    }
    return out;
}

}   // namespace

std::string capture_axis_links(const AxisLinkManager&            mgr,
                               const std::vector<const Figure*>& figures)
{
    std::vector<const AxesBase*> axes;
    std::vector<const AxesBase*> axes3d;
    std::string                  counts;
    for (const Figure* fig : figures)
    {
        if (!fig)
            continue;
        for (const auto& ax : fig->axes())
            axes.push_back(ax.get());   // null where a subplot is 3D
        for (const auto& ax : fig->all_axes())
            axes3d.push_back(ax.get());
        counts += (counts.empty() ? "" : ",") + std::to_string(fig->axes().size()) + ","
                  + std::to_string(fig->all_axes().size());
    }
    const auto index_in = [](const std::vector<const AxesBase*>& list, const AxesBase* ax)
    {
        const auto it = std::find(list.begin(), list.end(), ax);
        return it == list.end() ? -1 : static_cast<int>(it - list.begin());
    };
    std::string state = mgr.serialize([&](const Axes* ax) { return index_in(axes, ax); },
                                      [&](const Axes3D* ax) { return index_in(axes3d, ax); });
    if (state != "{}")
        state.insert(state.size() - 1,
                     std::string(",\"") + FIGURE_AXES_KEY + "\":[" + counts + "]");
    return state;
}

void restore_axis_links(AxisLinkManager&            mgr,
                        const std::string&          state,
                        const std::vector<Figure*>& figures,
                        bool                        keep_existing)
{
    std::vector<size_t> counts = read_figure_axes(state);
    if (counts.size() != figures.size() * 2)
    {
        // Without the counts a missing figure shifts every position after it.
        if (std::find(figures.begin(), figures.end(), nullptr) != figures.end())
            return;
        counts.clear();
        for (const Figure* fig : figures)
        {
            counts.push_back(fig->axes().size());
            counts.push_back(fig->all_axes().size());
        }
    }

    // The axes at a saved position; @p kind 0: axes(), 1: all_axes().
    const auto at = [&](int index, size_t kind) -> AxesBase*
    {
        if (index < 0)
            return nullptr;
        auto i = static_cast<size_t>(index);
        for (size_t f = 0; f < figures.size(); ++f)
        {
            const size_t n = counts[f * 2 + kind];
            if (i >= n)
            {
                i -= n;
                continue;
            }
            Figure* fig = figures[f];
            if (!fig)
                return nullptr;
            if (kind == 0)
                return i < fig->axes().size() ? fig->axes_mut()[i].get() : nullptr;
            return i < fig->all_axes().size() ? fig->all_axes_mut()[i].get() : nullptr;
        }
        return nullptr;
    };
    mgr.deserialize(
        state,
        [&at](int index) { return static_cast<Axes*>(at(index, 0)); },
        [&at](int index) { return dynamic_cast<Axes3D*>(at(index, 1)); },
        keep_existing);
}

std::vector<std::vector<size_t>> linked_x_plots(const AxisLinkManager& mgr, const Figure& figure)
{
    std::vector<std::vector<size_t>> out;
    for (const auto& [id, group] : mgr.groups())
    {
        if (!has_flag(group.axis, LinkAxis::X))
            continue;
        std::vector<size_t> plots;
        for (size_t i = 0; i < figure.axes().size(); ++i)
            if (figure.axes()[i] && group.contains(figure.axes()[i].get()))
                plots.push_back(i);
        if (plots.size() > 1)
            out.push_back(std::move(plots));
    }
    return out;
}

uint64_t axis_links_fingerprint(const AxisLinkManager&                                 mgr,
                                const std::vector<std::pair<uint64_t, const Figure*>>& figures)
{
    constexpr uint64_t PRIME = 1099511628211ULL;

    uint64_t   sum       = 0;   // groups have no order
    const auto add_group = [&](LinkAxis axis, uint64_t seed, const auto& is_member)
    {
        uint64_t h       = seed ^ static_cast<uint64_t>(axis);
        size_t   members = 0;
        for (const auto& [id, fig] : figures)
        {
            if (!fig)
                continue;
            const auto visit = [&](const auto& list)
            {
                for (size_t i = 0; i < list.size(); ++i)
                {
                    if (!list[i] || !is_member(list[i].get()))
                        continue;
                    h = (h ^ id) * PRIME;
                    h = (h ^ i) * PRIME;
                    ++members;
                }
            };
            visit(fig->axes());
            visit(fig->all_axes());
        }
        if (members >= 2)
            sum += h;
    };
    for (const auto& [group_id, group] : mgr.groups())
        add_group(group.axis,
                  1469598103934665603ULL,
                  [&g = group](const AxesBase* ax)
                  { return g.contains(dynamic_cast<const Axes*>(ax)); });
    for (const auto& [group_id, group] : mgr.groups_3d())
        add_group(group.axis,
                  1469598103934665603ULL * 3,
                  [&g = group](const AxesBase* ax)
                  { return g.contains(dynamic_cast<const Axes3D*>(ax)); });
    return sum;
}

}   // namespace spectra
