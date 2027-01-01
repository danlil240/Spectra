#pragma once

// inspector_fields.hpp — the fields of the Inspector that the command palette goes to.

#include <vector>

#include "ui/commands/palette_field.hpp"

namespace spectra
{
class AxesBase;
class Figure;
}   // namespace spectra

namespace spectra::ui
{

struct SelectionContext;

// PaletteField::tab of an Inspector field.
enum class InspectorTab : int
{
    Figure,
    Axes,
    Series,
};

// The fields the Inspector has for @p figure as it is: those of its look, of one axes and of
// one series.  The axes are the selected ones, those of the selected series, @p active (the
// last clicked), or the first.  The series is the selected one, or the first one shown, of
// those axes before the others.  Without axes or series their fields are left out.
std::vector<PaletteField> list_inspector_fields(Figure&                 figure,
                                                const SelectionContext& selection,
                                                const AxesBase*         active = nullptr);

}   // namespace spectra::ui
