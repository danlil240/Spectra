#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include "time_cursors.hpp"

struct ImDrawList;

namespace spectra
{

// Draws the cursors A and B over the plots they cross: their lines, the range
// between them, where the curves are at them, and the difference in the top plot.
class CursorOverlay
{
   public:
    void begin_frame() { index_.begin_frame(); }
    bool wants_frame() const { return index_.incomplete(); }

    // @p editing: show which of the two the keys and the next click move.
    void draw(const Figure&          figure,
              const CursorPair&      pair,
              const AxisLinkManager* links,
              probe::ProbeMode       mode,
              bool                   editing,
              ImDrawList*            dl);

   private:
    probe::XIndex index_;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
