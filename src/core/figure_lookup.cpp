#include "figure_lookup.hpp"

namespace spectra
{

AxesBase* find_axes(const Figure& fig, std::uint64_t axes_instance)
{
    if (axes_instance == 0)
        return nullptr;
    AxesBase* found = nullptr;
    fig.for_each_axes(
        [&](AxesBase* a)
        {
            if (!found && a->instance_id() == axes_instance)
                found = a;
        });
    return found;
}

Axes* find_axes2d(const Figure& fig, std::uint64_t axes_instance)
{
    return dynamic_cast<Axes*>(find_axes(fig, axes_instance));
}

Axes3D* find_axes3d(const Figure& fig, std::uint64_t axes_instance)
{
    return dynamic_cast<Axes3D*>(find_axes(fig, axes_instance));
}

Series* find_series(const Figure& fig, std::uint64_t series_instance)
{
    if (series_instance == 0)
        return nullptr;
    Series* found = nullptr;
    fig.for_each_axes(
        [&](AxesBase* a)
        {
            if (found)
                return;
            for (const auto& s : a->series())
                if (s && s->instance_id() == series_instance)
                    found = s.get();
        });
    return found;
}

AxesBase* find_series_owner(const Figure& fig, std::uint64_t series_instance)
{
    if (series_instance == 0)
        return nullptr;
    AxesBase* found = nullptr;
    fig.for_each_axes(
        [&](AxesBase* a)
        {
            if (found)
                return;
            for (const auto& s : a->series())
                if (s && s->instance_id() == series_instance)
                    found = a;
        });
    return found;
}

}   // namespace spectra