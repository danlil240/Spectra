#pragma once

// computed_curves.hpp — curves made with Transforms > Custom Formula and Transforms >
// Combine, as the app makes them.

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

#include "ui/commands/series_combine.hpp"
#include "ui/commands/series_transform.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/overlay/custom_transform_dialog.hpp"

namespace spectra::test
{

// The result of @p formula with the curve @p y of @p axes chosen.
inline Series& add_formula(Figure&             figure,
                           UndoManager&        undo,
                           const std::string&  formula,
                           Axes&               axes,
                           Series&             y,
                           SeriesTransformMode output = SeriesTransformMode::Copy)
{
    ui::CustomTransformDialog dialog;
    SeriesTransformHooks      hooks;
    hooks.figure_of = [&figure](Axes*) { return &figure; };
    dialog.set_undo_manager(&undo);
    dialog.set_series_transform_hooks(hooks);
    dialog.set_output_binding([&] { return output; }, [](SeriesTransformMode) {});
    dialog.open(&figure);
    SeriesTransformTargets chosen;
    chosen.targets = {{&axes, &y}};
    dialog.preselect(chosen);

    std::vector<const Series*> before;
    for (const auto& ax : figure.axes())
        for (const auto& s : ax->series())
            before.push_back(s.get());
    dialog.set_formula(formula);
    if (!dialog.apply())
        throw std::runtime_error(formula + ": " + dialog.validation_error());
    for (const auto& ax : figure.axes_mut())
        for (const auto& s : ax->series_mut())
            if (std::find(before.begin(), before.end(), s.get()) == before.end())
                return *s;
    throw std::runtime_error(formula + ": no result");
}

inline Series& add_combined(Figure&                     figure,
                            UndoManager&                undo,
                            SeriesCombineOp             op,
                            Axes&                       axes,
                            const std::vector<Series*>& curves)
{
    std::vector<SeriesTransformTarget> targets;
    for (Series* s : curves)
        targets.push_back({&axes, s});
    SeriesTransformSpec  spec;
    SeriesTransformHooks hooks;
    hooks.figure_of = [&figure](Axes*) { return &figure; };
    if (!make_combine_spec(targets, op, spec))
        throw std::runtime_error("no result");
    const auto done =
        apply_series_transform(targets, spec, SeriesTransformMode::Copy, &undo, hooks);
    return *done.created.at(0);
}

}   // namespace spectra::test
