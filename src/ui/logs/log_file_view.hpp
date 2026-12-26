#pragma once

// LogFileView — what a plugin adds to the Log Browser for one open log file
// (the PX4 add-on's ULog view: flight modes, events, parameters, presets).
//
// A plugin registers a factory with LogBrowserPanel::add_file_view(); the
// panel offers it every log it opens (and those already open), and a view the
// factory returns draws that file in place of the plain field tree.  The view
// lives as long as the file stays open, or until its factory is removed.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
}   // namespace spectra

namespace spectra::logs
{
class LogReader;
struct LogField;
}   // namespace spectra::logs

namespace spectra::ui::logs
{

class LogBrowserPanel;

class LogFileView
{
   public:
    virtual ~LogFileView() = default;

    // Draws the file below its header (inside the Log Browser window), in
    // place of the plain field tree.  `figure` is the one on screen, null on
    // the empty window.
    virtual void draw(Figure* figure) = 0;

    // A plain field of the file was plotted into `ax` (double-click or drag in
    // the field tree, the data sidebar).
    virtual void field_plotted(Axes& /*ax*/,
                               LineSeries& /*line*/,
                               const spectra::logs::LogField& /*field*/)
    {
    }

    // Once per frame with the figure on screen, before it is drawn.
    virtual void update_figure(Figure& /*figure*/) {}

    // Whether `figure` shows this file.  With several files open, the panel unfolds the one of
    // the figure on screen.
    virtual bool shows(const Figure& /*figure*/) const { return false; }

    // Whether `figure` has curves or plots that the view computed from this file: they have no
    // binding, so another file cannot take its place there.
    virtual bool shows_computed(const Figure& /*figure*/) const { return false; }

    // An undo step that plotted fields into `figure` is about to be undone: takes away what
    // the view put on the plots by itself (a subplot goes only when it is empty).  Later
    // update_figure() calls put it back where lines are left.
    virtual void before_undo(Figure& /*figure*/) {}

    // This file is about to take the place of that of `old`, a view of the same factory, on
    // the plots: they go on as they are, with the same time origin.
    virtual void take_place_of(LogFileView& /*old*/) {}

    // What ties the plots on screen to the file, without its data.
    struct PlotState
    {
        virtual ~PlotState() = default;
    };
    // The file is being closed: its plots stay, and undo opens it again with a new view, made
    // by the same factory, which gets this.
    virtual std::unique_ptr<PlotState> take_plot_state() { return nullptr; }
    virtual void                       give_plot_state(std::unique_ptr<PlotState> /*state*/) {}
};

// The file a factory is offered.  `reader` outlives the view.
struct LogFileInfo
{
    uint32_t                        id = 0;   // the file id of drag payloads
    std::string                     path;
    std::string                     name;   // without directories
    const spectra::logs::LogReader* reader = nullptr;
};

// Null when the factory has nothing to add for this file.
using LogFileViewFactory =
    std::function<std::unique_ptr<LogFileView>(LogBrowserPanel& panel, const LogFileInfo& file)>;

}   // namespace spectra::ui::logs
