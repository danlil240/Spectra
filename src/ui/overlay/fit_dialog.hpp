#pragma once

// fit_dialog.hpp — Fit...: finds the line, polynomial, exponential, power, sine or own
// formula that is nearest to a series, shows it with its numbers and adds it to the plot.

#ifdef SPECTRA_USE_IMGUI

    #include <atomic>
    #include <cstdint>
    #include <functional>
    #include <future>
    #include <map>
    #include <memory>
    #include <optional>
    #include <spectra/fwd.hpp>
    #include <string>
    #include <vector>

    #include "core/live_objects.hpp"
    #include "ui/commands/series_fit.hpp"

namespace spectra
{

class UndoManager;
namespace ui::settings
{
class SettingsStore;
}

class FitDialog
{
   public:
    struct Host
    {
        // The figure in front.
        std::function<Figure*()> figure;
        // The range between the cursors, when both are placed.
        std::function<std::optional<CursorRange>(const Figure&)> cursor_range;
        // What was added, with the text that says everything about it.
        std::function<void(const std::string& equation, const std::string& text)> added;
        UndoManager*                                                              undo = nullptr;
    };
    void set_host(Host host) { host_ = std::move(host); }
    // Keeps the own formulas with which a curve was added.
    void set_settings_store(ui::settings::SettingsStore* store) { store_ = store; }

    enum class Range : uint8_t
    {
        All,
        Visible,   // what the plot shows
        Cursors,   // between the cursors A and B
    };

    // On this series; null: the first one of the figure.
    void open(Series* series);
    void close();
    bool is_open() const { return open_; }

    // Once per ImGui frame.
    void draw();
    // A fit is being computed, or is due: frames are needed to show it.
    bool wants_frames() const { return open_ && (job_ != nullptr || due_); }

    // As the controls do.
    const FitSettings& settings() const { return settings_; }
    void               set_settings(const FitSettings& settings);
    // The first time the own formula is chosen it is the one used last.
    void choose_model(FitModel model);
    void set_formula(const std::string& formula);
    void set_range(Range range) { range_ = range; }
    void set_residuals(bool on) { residuals_ = on; }

    // The fit of what is chosen now, once it is computed; null until then.
    const FitResult* result() const;
    // Starts and picks up the work in the other thread.
    void update(double now);
    // What the Add button does; false when there is nothing to add.
    bool apply();

   private:
    // What a fit is of.
    struct Request
    {
        std::uint64_t series = 0;
        FitSettings   settings;
        Range         range = Range::All;
        bool          dates = false;

        bool operator==(const Request&) const = default;
    };
    // Its samples: a live series and a dragged cursor change them all the time.
    struct State
    {
        std::uint64_t         generation = 0;
        std::optional<double> from;
        std::optional<double> to;

        bool operator==(const State&) const = default;

        [[nodiscard]] std::optional<XRange> range() const
        {
            return from ? std::optional(XRange{*from, *to}) : std::nullopt;
        }
    };
    struct Shown
    {
        FitResult           fit;
        std::vector<double> x;   // some of the samples
        std::vector<double> y;
        std::vector<double> curve_x;
        std::vector<double> curve_y;
    };
    struct Job
    {
        Request                    request;
        State                      state;
        std::unique_ptr<FitSource> source;
        std::atomic<bool>          stop = false;
        std::future<Shown>         done;   // last: waited for first

        ~Job() { stop = true; }
    };
    struct Target
    {
        Axes*   axes   = nullptr;
        Series* series = nullptr;
    };

    std::vector<Target>        targets(Figure& figure) const;
    std::optional<Target>      target(const std::vector<Target>& all) const;
    std::optional<CursorRange> between(const Figure& figure, const Axes& axes) const;

    // There is a fit, and it is of what the fields say now.
    bool can_add() const;
    void draw_curve_choice();
    void draw_formula();
    void draw_used_formulas();
    void draw_result(const Target& target);

    Host                         host_;
    ui::settings::SettingsStore* store_ = nullptr;

    bool              open_  = false;
    bool              focus_ = false;   // opened, or asked for again
    SeriesRef<Series> series_;
    FitSettings       settings_;
    Range             range_     = Range::All;
    bool              residuals_ = false;
    // Where the search starts, by name: kept while the formula is changed.
    std::map<std::string, double> starts_;
    std::vector<std::string>      names_;   // of the formula
    std::string                   formula_problem_;
    bool                          formula_offered_ = false;
    bool                          focus_formula_   = false;   // just chosen: typed at once
    // The highest that the fits of this curve were drawn, at a scale of 1: what is below
    // keeps its place.
    float result_height_ = 0.0f;

    std::unique_ptr<Job> job_;
    Request              request_;   // of shown_
    State                state_;
    Request              wanted_;
    bool                 due_        = false;
    bool                 has_result_ = false;
    Shown                shown_;
    double               started_ = -1.0;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
