#pragma once

// Theme colours of message fields and states, the same in the topic list and the echo.

#include "ui/theme/theme.hpp"
#include "ui/theme/theme_imgui.hpp"

namespace spectra::adapters::ros2::field_colors
{

inline ImVec4 number()
{
    return spectra::ui::to_imvec4(spectra::ui::theme().accent, 1.0f);
}
inline ImVec4 text()
{
    return spectra::ui::to_imvec4(spectra::ui::theme().success, 1.0f);
}
inline ImVec4 nested()
{
    return spectra::ui::to_imvec4(spectra::ui::theme().text_secondary, 1.0f);
}
inline ImVec4 array()
{
    return spectra::ui::to_imvec4(spectra::ui::theme().info, 1.0f);
}

inline ImVec4 active()
{
    return spectra::ui::to_imvec4(spectra::ui::theme().success, 1.0f);
}
inline ImVec4 paused()
{
    return spectra::ui::to_imvec4(spectra::ui::theme().warning, 1.0f);
}
inline ImVec4 stale()
{
    return spectra::ui::to_imvec4(spectra::ui::theme().text_tertiary, 1.0f);
}

}   // namespace spectra::adapters::ros2::field_colors
