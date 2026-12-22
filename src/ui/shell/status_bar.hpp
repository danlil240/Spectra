#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <cstddef>
    #include <cstdint>
    #include <functional>
    #include <utility>
    #include <vector>

namespace spectra
{
class LayoutManager;
}

namespace spectra::ui::shell
{
enum class StatusAlign
{
    Left,
    Center,
    Right
};

struct StatusSegment
{
    StatusAlign           align = StatusAlign::Left;
    std::function<void()> draw_fn;
};

class StatusBar
{
   public:
    void                    set_layout_manager(spectra::LayoutManager* lm);
    spectra::LayoutManager* layout_manager() const;

    void add_segment(StatusSegment segment);
    void clear();
    void draw();

    // Segments of plugins: they stay until removed (clear() keeps them) and
    // are drawn at the start of the right column.
    uint64_t add_plugin_segment(std::function<void()> draw_fn);
    void     remove_plugin_segment(uint64_t id);
    size_t   plugin_segment_count() const { return plugin_segments_.size(); }

   private:
    spectra::LayoutManager*                                 layout_manager_ = nullptr;
    std::vector<StatusSegment>                              segments_;
    std::vector<std::pair<uint64_t, std::function<void()>>> plugin_segments_;
    uint64_t                                                next_plugin_segment_ = 1;
};
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
