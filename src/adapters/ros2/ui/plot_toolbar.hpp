#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <functional>
    #include <string>

namespace spectra::adapters::ros2
{

// Mutable toolbar state (time window synced from subplot manager each frame).
struct PlotToolbarState
{
    float       time_window_s{30.0f};
    bool        live{true};
    bool        x_links_enabled{true};
    bool        pruning_enabled{true};
    float       prune_buffer_s{60.0f};
    int         active_slot{1};    // selected plot (1-based); < 1 when none is selected
    std::string target_label;      // what the buttons act on: "all plots" / "plot 2"
    bool        bag_mode{false};   // a bag is open: no live edge, no scrolling window

    // Bag recording (live mode only).
    bool        record_available{false};   // show the Record button
    bool        recording{false};
    bool        record_dropped{false};   // the writer queue overflowed: warn
    std::string record_text;             // "REC 0:12  340 msgs  3 dropped" while recording
};

struct PlotToolbarActions
{
    std::function<void(float)> set_time_window;
    std::function<void(bool)>  set_live;
    std::function<void()>      autofit;
    std::function<void()>      clear_plot;
    std::function<void()>      add_subplot;
    std::function<void()>      remove_subplot;
    std::function<void(bool)>  set_x_links;
    std::function<void()> open_expression_editor;   // "fx": computed series for the selected plot
    std::function<void()> export_screenshot;
    std::function<void()> export_video;
    std::function<void()> export_csv;       // selected plot, or all when none is selected
    std::function<void()> export_csv_all;   // every plot
    std::function<void()> copy_tsv;
    std::function<void()> toggle_record;
    std::function<void(bool)>  set_pruning;
    std::function<void(float)> set_prune_buffer;
};

// Draw the plot-area toolbar strip. Returns the height consumed (for layout).
float draw_plot_toolbar(PlotToolbarState& state, const PlotToolbarActions& actions);

}   // namespace spectra::adapters::ros2

#endif   // SPECTRA_USE_IMGUI
