#pragma once

#include <memory>
#include <string>
#include <vector>

#include "display/display_registry.hpp"

namespace spectra::adapters::ros2
{

// The topic a new display starts on, among those that exist with a type it can show: its
// own default, else one that ends with the default's name (/front/scan for /scan), else
// the first by name.  The default when there is none, so that it shows up once published.
std::string initial_topic(const DisplayPlugin& display, const DisplayContext& context);

class DisplaysPanel
{
   public:
    void               set_title(const std::string& title) { title_ = title; }
    const std::string& title() const { return title_; }

    int  selected_index() const { return selected_index_; }
    void set_selected_index(int index) { selected_index_ = index; }

    // Drawn above the list (the choice of the fixed frame).
    void set_header(std::function<void()> draw_header) { header_ = std::move(draw_header); }

    void draw(bool*                                        p_open,
              const DisplayRegistry&                       registry,
              const DisplayContext&                        context,
              std::vector<std::unique_ptr<DisplayPlugin>>& displays);

   private:
    std::string           title_{"Displays"};
    int                   selected_index_{-1};
    std::function<void()> header_;
};

}   // namespace spectra::adapters::ros2
