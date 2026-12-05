#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/dock_slot.hpp"

    #include "imgui.h"

namespace spectra::ui::shell
{
int dock_dir_for(DockSlot slot)
{
    switch (slot)
    {
        case DockSlot::Left:
            return ImGuiDir_Left;
        case DockSlot::Right:
            return ImGuiDir_Right;
        case DockSlot::Bottom:
            return ImGuiDir_Down;
        case DockSlot::Center:
        case DockSlot::Floating:
            break;
    }
    return -1;
}

float dock_ratio_for(DockSlot slot)
{
    switch (slot)
    {
        case DockSlot::Left:
            return 0.22f;
        case DockSlot::Right:
            return 0.26f;
        case DockSlot::Bottom:
            return 0.28f;
        case DockSlot::Center:
        case DockSlot::Floating:
            break;
    }
    return 0.0f;
}
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
