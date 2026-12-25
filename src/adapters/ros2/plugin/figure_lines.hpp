#pragma once

// The axes and lines of figures, those of a right y axis (Axes::twinx())
// included.

#include <cstdint>
#include <memory>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <utility>

namespace spectra::adapters::ros2
{

// fn(Axes&)
template <class Fn>
void for_each_axes(Figure& figure, Fn&& fn)
{
    for (auto& ax : figure.axes_mut())
    {
        if (!ax)
            continue;
        fn(*ax);
        if (Axes* twin = ax->twin())
            fn(*twin);
    }
}

// fn(LineSeries&, Axes&)
template <class Fn>
void for_each_line(std::span<Figure* const> figures, Fn&& fn)
{
    for (Figure* figure : figures)
    {
        if (!figure)
            continue;
        for_each_axes(*figure,
                      [&](Axes& ax)
                      {
                          for (const auto& s : ax.series())
                          {
                              if (auto* line = dynamic_cast<LineSeries*>(s.get()))
                                  fn(*line, ax);
                          }
                      });
    }
}

// The line `instance` and its axes in `figures`, or nulls.
inline std::pair<LineSeries*, Axes*> find_line(std::span<Figure* const> figures, uint64_t instance)
{
    std::pair<LineSeries*, Axes*> found{nullptr, nullptr};
    for_each_line(figures,
                  [&](LineSeries& line, Axes& ax)
                  {
                      if (line.instance_id() == instance)
                          found = {&line, &ax};
                  });
    return found;
}

}   // namespace spectra::adapters::ros2
