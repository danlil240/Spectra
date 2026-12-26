#include "ui/data_sidebar/palette_signals.hpp"

#include <utility>

#include <spectra/series.hpp>

#include "ui/data_sidebar/data_sidebar_model.hpp"

namespace spectra::ui::data_sidebar
{

std::vector<PaletteSignal> list_palette_signals(const DataSidebarModel& model)
{
    std::vector<PaletteSignal> out;
    for (size_t p = 0; p < model.provider_count(); ++p)
    {
        for (const DataSource& source : model.sources(p))
        {
            for (const DataField& field : source.fields)
            {
                PaletteSignal s;
                s.name   = field.group.empty() ? field.name : field.group + "/" + field.name;
                s.source = source.name;
                s.unit   = field.unit;
                if (field.disabled)
                    s.disabled = field.reason.empty() ? "not numeric" : field.reason;
                if (const Series* series = model.plotted_series(p, source.key, field.key))
                {
                    s.plotted = true;
                    s.color   = series->color();
                }
                s.provider   = p;
                s.source_key = source.key;
                s.field_key  = field.key;
                out.push_back(std::move(s));
            }
        }
    }
    return out;
}

PlotResult plot_palette_signal(DataSidebarModel&                  model,
                               const PaletteSignal&               signal,
                               PaletteSignalPlace                 place,
                               const std::function<PlotTarget()>& target)
{
    const auto plot = [&](const PlotTarget& t)
    { return model.plot_field(signal.provider, signal.source_key, signal.field_key, t); };
    if (place == PaletteSignalPlace::NewSubplot && model.has_placer())
        return model.plot_in(DataSidebarModel::PlotPlace::NewSubplot, plot);
    return plot(target());
}

}   // namespace spectra::ui::data_sidebar
