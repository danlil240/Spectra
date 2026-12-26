#include "ui/shell/docking_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace spectra::ui::shell
{

std::string docking_text(std::string_view settings, std::span<const std::string> panels)
{
    // "[Window][Topics]", lines of values, an empty line; the next one.
    std::string out;
    bool        placed = false;
    for (size_t at = settings.find('['); at < settings.size();)
    {
        const size_t           next    = settings.find("\n[", at);
        const std::string_view section = settings.substr(at, next - at);
        at = next == std::string_view::npos ? settings.size() : next + 1;

        constexpr std::string_view WINDOW = "[Window][";
        bool                       keep   = section.starts_with("[Docking]");
        if (section.starts_with(WINDOW))
        {
            const std::string_view head   = section.substr(0, section.find('\n'));
            const size_t           end    = std::max(head.rfind(']'), WINDOW.size());
            const std::string_view title  = head.substr(WINDOW.size(), end - WINDOW.size());
            const bool             docked = section.find("\nDockId=") != std::string_view::npos;
            keep   = docked || std::ranges::find(panels, title) != panels.end();
            placed = placed || docked;
        }
        if (keep)
            out.append(section).append("\n");
    }
    return placed ? out : std::string();
}

std::string scaled_docking_text(std::string_view text, float factor)
{
    std::string out;
    out.reserve(text.size() + 16);
    while (!text.empty())
    {
        // " SizeRef=300,600", "Size=300,600"
        const size_t key  = text.find("Size");
        const size_t from = key == std::string_view::npos ? key : text.find('=', key);
        if (from == std::string_view::npos)
            break;
        out.append(text.substr(0, from + 1));
        text.remove_prefix(from + 1);
        for (const char after : {',', '\0'})
        {
            const size_t      digits = std::min(text.find_first_not_of("0123456789"), text.size());
            const std::string number(text.substr(0, digits));
            if (digits == 0 || digits > 6)
                break;
            out += std::to_string(std::lround(std::atof(number.c_str()) * factor));
            text.remove_prefix(digits);
            if (after == '\0' || !text.starts_with(after))
                break;
            out += after;
            text.remove_prefix(1);
        }
    }
    return out.append(text);
}

}   // namespace spectra::ui::shell
