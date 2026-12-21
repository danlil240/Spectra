#pragma once

// Legend "solo": double-clicking a legend entry shows only that series in its
// axes; double-clicking it again restores the visibility every series had
// before.  Non-destructive: state is keyed by instance IDs (never reused),
// saved visibilities of series removed while soloed are skipped on restore,
// and series added while soloed are left alone.  Header-only and
// toolkit-free so it can be unit tested.

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace spectra
{

class LegendSolo
{
   public:
    // Solo @p target in @p axes, or restore when @p target is already the
    // soloed series.  Soloing another entry while one is soloed switches the
    // solo and keeps the original visibilities for the eventual restore.
    // Returns true when @p target is soloed afterwards.
    //
    // Undo and redo change visibilities without telling this class, so what it
    // recorded counts only while the visibilities still show that solo: a solo
    // that was undone is forgotten, and a restore that was undone (the solo is
    // shown again) is a solo again.
    bool toggle(AxesBase& axes, Series& target)
    {
        const std::uint64_t axes_id = axes.instance_id();
        auto                it      = states_.find(axes_id);
        if (it != states_.end())
        {
            const Series* was = find(axes, it->second.soloed);
            if (was == nullptr)
            {
                // The soloed series is gone (removed, or the axes cleared and
                // filled again): give the saved visibilities back to the
                // series still there and start over, so a new solo saves a
                // fresh snapshot.
                if (it->second.active)
                    restore(axes, it->second);
                states_.erase(it);
                it = states_.end();
            }
            else if (!shows_solo(axes, it->second, *was))
            {
                // Not shown (the solo was undone, or visibilities changed
                // since): the saved snapshot is stale.
                states_.erase(it);
                it = states_.end();
            }
            else
                it->second.active = true;
        }
        if (it != states_.end() && it->second.soloed == target.instance_id())
        {
            restore(axes, it->second);
            // Kept, inactive: an undo of this restore shows the solo again.
            it->second.active = false;
            return false;
        }
        if (it == states_.end())
        {
            State st;
            for_each_series(axes,
                            [&](const Series& s)
                            { st.saved.emplace_back(s.instance_id(), s.visible()); });
            it = states_.emplace(axes_id, std::move(st)).first;
        }
        it->second.soloed = target.instance_id();
        it->second.active = true;
        for_each_series(axes,
                        [&](Series& s) { s.visible(s.instance_id() == target.instance_id()); });
        return true;
    }

    // Soloed series of @p axes, or nullptr (none soloed, the soloed series was
    // removed from the axes, or the visibilities no longer show the solo).
    const Series* soloed(const AxesBase& axes) const
    {
        auto it = states_.find(axes.instance_id());
        if (it == states_.end())
            return nullptr;
        const Series* found = find(axes, it->second.soloed);
        return found && shows_solo(axes, it->second, *found) ? found : nullptr;
    }

    void clear() { states_.clear(); }

   private:
    struct State
    {
        std::uint64_t                               soloed = 0;
        bool                                        active = false;   // false: restored
        std::vector<std::pair<std::uint64_t, bool>> saved;
    };

    static const Series* find(const AxesBase& axes, std::uint64_t id)
    {
        const Series* found = nullptr;
        for_each_series(axes,
                        [&](const Series& s)
                        {
                            if (s.instance_id() == id)
                                found = &s;
                        });
        return found;
    }

    // True when @p only is the one visible series of @p axes (twin included)
    // among those @p st saved: series added since are left alone, so they do
    // not count.
    static bool shows_solo(const AxesBase& axes, const State& st, const Series& only)
    {
        bool shows = true;
        for_each_series(axes,
                        [&](const Series& s)
                        {
                            const std::uint64_t id = s.instance_id();
                            for (const auto& saved : st.saved)
                            {
                                if (saved.first == id)
                                {
                                    if (s.visible() != (&s == &only))
                                        shows = false;
                                    break;
                                }
                            }
                        });
        return shows;
    }

    template <typename Fn>
    static void for_each_series(const AxesBase& axes, Fn&& fn)
    {
        for (const auto& s : axes.series())
            if (s)
                fn(*s);
        if (const auto* ax2d = dynamic_cast<const Axes*>(&axes); ax2d && ax2d->twin())
        {
            for (const auto& s : ax2d->twin()->series())
                if (s)
                    fn(*s);
        }
    }

    static void restore(AxesBase& axes, const State& st)
    {
        for_each_series(axes,
                        [&](Series& s)
                        {
                            for (const auto& [id, vis] : st.saved)
                            {
                                if (id == s.instance_id())
                                {
                                    s.visible(vis);
                                    break;
                                }
                            }
                        });
    }

    std::unordered_map<std::uint64_t, State> states_;
};

}   // namespace spectra
