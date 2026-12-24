#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/canvas_host.hpp"

namespace spectra::ui::shell
{
CanvasHost::CanvasHost(spectra::LayoutManager* layout_manager) : layout_manager_(layout_manager) {}

void CanvasHost::set_layout_manager(spectra::LayoutManager* lm)
{
    layout_manager_ = lm;
}

spectra::LayoutManager* CanvasHost::layout_manager() const
{
    return layout_manager_;
}

}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
