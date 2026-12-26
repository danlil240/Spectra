// palette_signals.hpp — the Data sidebar's fields as signals of the command
// palette (Ctrl+K).

#pragma once

#include <functional>
#include <vector>

#include "ui/commands/palette_signal.hpp"
#include "ui/data_sidebar/data_provider.hpp"

namespace spectra::ui::data_sidebar
{

class DataSidebarModel;

// Every field of the loaded sources, in the sidebar's order, whatever its
// search or its collapsed groups show.  refresh() the model first: it lists
// itself only while the sidebar is open.
std::vector<PaletteSignal> list_palette_signals(const DataSidebarModel& model);

// Plots `signal` like the sidebar does (one undo step).  `target` gives the
// active plot; it is asked only when that is where the signal goes, because it
// may make a figure.
PlotResult plot_palette_signal(DataSidebarModel&                  model,
                               const PaletteSignal&               signal,
                               PaletteSignalPlace                 place,
                               const std::function<PlotTarget()>& target);

}   // namespace spectra::ui::data_sidebar
