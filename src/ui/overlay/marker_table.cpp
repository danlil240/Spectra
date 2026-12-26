#ifdef SPECTRA_USE_IMGUI

    #include "marker_table.hpp"

    #include <algorithm>
    #include <initializer_list>
    #include <spectra/axes.hpp>

    #include "axis_readout.hpp"
    #include "marker_actions.hpp"
    #include "ui/data/clipboard_export.hpp"
    #include "ui/data/series_statistics.hpp"

namespace spectra
{

namespace
{
struct Coordinate
{
    char            axis;
    ui::ReadoutAxis which;   // 2D tips
    double DataMarker::*value;
};
constexpr Coordinate X{'x', ui::ReadoutAxis::X, &DataMarker::data_x};
constexpr Coordinate Y{'y', ui::ReadoutAxis::Y, &DataMarker::data_y};

bool is_date(const DataMarker& m, const Coordinate& c)
{
    return !m.is_3d && ui::axis_is_datetime(m.axes.get(), c.which);
}
}   // namespace

size_t marker_reference(const std::vector<DataMarker>& markers, const std::vector<size_t>& rows)
{
    const auto it =
        std::ranges::find_if(rows, [&markers](size_t i) { return markers[i].reference; });
    return it == rows.end() ? 0 : static_cast<size_t>(it - rows.begin());
}

std::string marker_table(const std::vector<DataMarker>& markers,
                         const std::vector<size_t>&     rows,
                         char                           sep)
{
    if (rows.empty())
        return {};
    const DataMarker& from = markers[rows[marker_reference(markers, rows)]];
    const bool any_3d      = std::ranges::any_of(rows, [&](size_t i) { return markers[i].is_3d; });
    const auto dates       = [&](const Coordinate& c)
    { return std::ranges::all_of(rows, [&](size_t i) { return is_date(markers[i], c); }); };
    // " (UTC+2)" when all the times are in that zone.
    const auto zone = [&](const Coordinate& c) -> std::string
    {
        if (!dates(c))
            return {};
        const auto value        = [&](size_t i) { return markers[i].*c.value; };
        const auto [lo, hi]     = std::ranges::minmax(rows, {}, value);
        const std::string label = ui::zone_label(markers[lo].axes.get(), value(lo), value(hi));
        return label.empty() ? label : " (" + label + ")";
    };
    const auto text = [](const DataMarker& m, const Coordinate& c)
    { return exact_text(m.is_3d ? nullptr : m.axes.get(), c.axis, m.*c.value); };
    const auto difference = [&from](const DataMarker& m, const Coordinate& c)
    {
        return is_date(m, c) == is_date(from, c)
                   ? exact_text(nullptr, c.axis, m.*c.value - from.*c.value)
                   : std::string();
    };

    std::string out;
    const auto  line = [&](std::initializer_list<std::string> cells)
    {
        bool first = true;
        for (const std::string& cell : cells)
        {
            if (!first)
                out += sep;
            out += delimited_cell(cell, sep);
            first = false;
        }
    };
    line({"series", "x" + zone(X), "y" + zone(Y)});
    if (any_3d)
        out += std::string(1, sep) + "z";
    out += sep;
    line({dates(X) ? "dx (s)" : "dx", dates(Y) ? "dy (s)" : "dy"});
    if (any_3d)
        out += std::string(1, sep) + "dz";
    out += '\n';
    for (const size_t i : rows)
    {
        const DataMarker& m = markers[i];
        line({marker_series_name(m), text(m, X), text(m, Y)});
        if (any_3d)
            out += sep + (m.is_3d ? exact_text(nullptr, 'z', m.data_z) : std::string());
        out += sep;
        line({difference(m, X), difference(m, Y)});
        if (any_3d)
            out += sep
                   + (m.is_3d && from.is_3d ? exact_text(nullptr, 'z', m.data_z - from.data_z)
                                            : std::string());
        out += '\n';
    }
    return out;
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
