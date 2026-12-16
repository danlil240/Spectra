#pragma once

// Px4LogFileView — the PX4 add-on's view of a ULog in the main app's Log
// Browser (a ui::logs::LogFileView, see px4_plugin.hpp).  It shows what
// spectra-px4 shows for a log file: the ULog panel (topics, metadata, info,
// parameters, logged messages), fields plotted with their derived signals,
// flight-mode bands and event lines on their plots, presets drawn into a new
// figure, and CSV export of the plotted fields (see Px4LogView).
//
// Its fields are dragged with the payload PX4_FIELD_DRAG_TYPE, whose source_id
// is the Log Browser's file id.

#include <cstdint>
#include <string>
#include <vector>

#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "adapters/px4/ui/px4_log_view.hpp"
#include "ui/logs/log_file_view.hpp"

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
}   // namespace spectra

namespace spectra::logs
{
class ULogLogReader;
}

namespace spectra::ui::logs
{
class LogBrowserPanel;
}

namespace spectra::px4
{

class Px4LogFileView final : public ui::logs::LogFileView
{
   public:
    // `reader` and `panel` outlive the view.  `presets_dir`: the folder of
    // saved presets.
    Px4LogFileView(ui::logs::LogBrowserPanel& panel,
                   const logs::ULogLogReader& reader,
                   uint32_t                   file_id,
                   std::string                name,
                   std::string                presets_dir);
    ~Px4LogFileView() override;

    Px4LogView&       log() { return view_; }
    const Px4LogView& log() const { return view_; }
    uint32_t          file_id() const { return file_id_; }

    // Plots a ULog field (or derived signal) into `target` (or the panel's
    // AxesProvider's axes), with the log's flight modes and events.  Null with
    // the panel's status set on failure.
    LineSeries* plot_field(const std::string& topic,
                           const std::string& path,
                           uint8_t            multi_id,
                           Axes*              target = nullptr);
    // A field, or every field of a topic (empty `field`), dragged from the
    // ULog panel.  Returns how many series were added.
    size_t plot_payload(const Px4FieldDragPayload& payload, Axes* target = nullptr);

    // Preset names: the built-in ones, then those saved in the presets folder.
    std::vector<std::string> preset_names() const;
    // Draws the preset `name` into a new figure (the panel's FigureFactory).
    bool               apply_preset(const std::string& name);
    const std::string& presets_dir() const { return presets_dir_; }

    // Writes the fields of this log plotted in `figure` to `path` as CSV.
    bool export_csv(const Figure& figure, const std::string& path);

    // Moves the time axes of `figure` that show this log so `t` is centred.
    bool center_on(Figure& figure, double t);

    // ─── LogFileView ─────────────────────────────────────────────────────

    void draw(Figure* figure) override;
    void field_plotted(Axes& ax, LineSeries& line, const spectra::logs::LogField& field) override;
    void update_figure(Figure& figure) override { view_.update(figure); }

   private:
    ui::logs::LogBrowserPanel& browser_;
    Px4LogView                 view_;
    uint32_t                   file_id_ = 0;
    std::string                name_;
    std::string                presets_dir_;
    std::vector<std::string>   preset_menu_;             // read when the menu opens
    Figure*                    draw_figure_ = nullptr;   // draw()'s figure, only while it runs
};

// Makes a Px4LogFileView for each PX4 ULog the Log Browser opens.  An empty
// `presets_dir` means Px4Session::default_presets_dir().
ui::logs::LogFileViewFactory make_ulog_file_view_factory(std::string presets_dir = {});

// The PX4 view of `file_id`, or null (not open, or not a ULog).
Px4LogFileView* find_px4_file_view(const ui::logs::LogBrowserPanel& panel, uint32_t file_id);

}   // namespace spectra::px4
