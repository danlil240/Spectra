#pragma once

// palette_field.hpp — a field of the Inspector or of Settings as the command palette lists it.
// The palette knows nothing about the panels: the window gives it a list and a function that
// goes to one (ui/overlay/inspector_fields.hpp, ui/settings/settings_fields.hpp).

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

struct PaletteField
{
    enum class Panel : uint8_t
    {
        Inspector,
        Settings,
    };

    std::string name;       // "X Axis Range"
    std::string where;      // "Inspector, Axes 1"
    std::string keywords;   // other words people look for: "limits min max"

    // Which field it is, for the function that goes there.
    Panel       panel = Panel::Inspector;
    int         tab   = 0;   // of that panel
    std::string section;     // heading and label as the panel draws them
    std::string label;
    int         axes_index = -1;   // Inspector: the axes' slot in the figure
    uint64_t    series_id  = 0;    // Inspector: Series::instance_id()
};

// How well `query` finds a field, on the scale of CommandRegistry::fuzzy_score(), 0 = not at
// all.  As with signals, a command found equally well comes first.
int palette_field_score(const PaletteField& field, std::string_view query);

// Indices of the fields `query` finds, best first, else in their order.  An empty query finds
// none: the palette opens with commands.
std::vector<size_t> search_palette_fields(const std::vector<PaletteField>& fields,
                                          std::string_view                 query);

}   // namespace spectra
