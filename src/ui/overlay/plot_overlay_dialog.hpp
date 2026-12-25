#pragma once
#ifdef SPECTRA_USE_IMGUI

    #include <spectra/fwd.hpp>
    #include <string>

    #include "core/live_objects.hpp"

struct ImFont;

namespace spectra
{
class Figure;
class UndoManager;
}   // namespace spectra

namespace spectra::ui
{

// Modal for adding reference lines or plotting y = f(x) on the active 2D axes.
class PlotOverlayDialog
{
   public:
    enum class Mode
    {
        HorizontalLine,
        VerticalLine,
        Function,
    };

    // @p figure is the figure that owns @p axes: the undo step is recorded
    // on it.
    void open(Figure* figure, Axes* axes, Mode mode, UndoManager* undo = nullptr);
    void close();
    bool is_open() const { return open_; }
    void draw();
    void set_fonts(ImFont* body, ImFont* heading);

   private:
    void apply();
    void validate_function();

    bool          open_     = false;
    Mode          mode_     = Mode::HorizontalLine;
    Figure*       figure_   = nullptr;
    LivePtr<Axes> axes_     = nullptr;
    UndoManager*  undo_mgr_ = nullptr;

    double value_        = 0.0;
    double xmin_         = -1.0;
    double xmax_         = 1.0;
    int    samples_      = 200;
    bool   own_samples_  = false;   // the user set samples_, else it follows the curve
    bool   too_few_      = false;   // samples_ do not show the curve as it is
    char   formula_[256] = "x^2";

    std::string validation_error_;
    bool        formula_valid_ = false;

    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;
};

}   // namespace spectra::ui

#endif
