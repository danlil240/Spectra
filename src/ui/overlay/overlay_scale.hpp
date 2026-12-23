#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <imgui.h>

namespace spectra::ui
{

// The UI scale setting for what the overlays draw with explicit sizes: data
// tips, tooltips, crosshair labels, annotations.  AddText() with a font size
// does not apply it (ThemeManager::apply_to_imgui() puts it in the style).
inline float overlay_scale()
{
    return ImGui::GetStyle().FontScaleMain;
}

inline float overlay_font_size(const ImFont* font, float factor = 1.0f)
{
    return font->LegacySize * factor * overlay_scale();
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
