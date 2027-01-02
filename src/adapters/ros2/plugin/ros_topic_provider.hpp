#pragma once

// RosTopicProvider — the Data sidebar's "ROS 2 topics": every topic the
// process's RosCore knows, with the numeric fields of its type, plotted live
// through one window's RosLivePlots.
//
// Sources are topics, sorted by name (detail: the type); fields are the
// type's numeric paths, grouped by their parent ("linear" for "linear.x").
// A topic's state is the live plots' (Stopped / Running / Faulted); starting
// it from the sidebar subscribes without plotting.
//
// While a bag is open, its topics are listed as well.  They are plotted from
// the recording (RosBagPlots), every other topic live.
//
// Threading: app thread.

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "ui/data_sidebar/data_provider.hpp"

namespace spectra::adapters::ros2
{

class RosBagPlots;
class RosCore;
class RosLivePlots;

class RosTopicProvider final : public ui::data_sidebar::DataProvider
{
   public:
    // All must outlive the provider; `bag_plots` may be null (live only).
    RosTopicProvider(RosCore& core, RosLivePlots& plots, RosBagPlots* bag_plots = nullptr);
    ~RosTopicProvider() override;

    std::string_view id() const override { return "ros_topics"; }
    std::string_view title() const override { return "ROS 2 topics"; }
    ui::Icon         icon() const override { return ui::Icon::Broadcast; }

    void list_sources(std::vector<ui::data_sidebar::DataSource>& out) override;
    ui::data_sidebar::PlotResult plot_field(uint64_t                            source_key,
                                            uint64_t                            field_key,
                                            const ui::data_sidebar::PlotTarget& target) override;
    bool                         set_source_running(uint64_t source_key, bool run) override;
    std::string                  empty_hint() const override { return "No ROS 2 topics seen yet"; }

    // Plots `field` of `topic` into target.axes, or the topic's most useful
    // numeric field when `field` is empty (its type: `type_hint`, else the
    // open bag's, else the live graph's).  The status line's text in the
    // result.
    ui::data_sidebar::PlotResult plot_topic(const std::string&                  topic,
                                            std::string                         field,
                                            const std::string&                  type_hint,
                                            const ui::data_sidebar::PlotTarget& target);

    // Plots `field` of `topic` into target.axes (the status line's text in
    // the result).
    ui::data_sidebar::PlotResult plot_topic_field(const std::string&                  topic,
                                                  const std::string&                  field,
                                                  const ui::data_sidebar::PlotTarget& target);

    // Called after a field was plotted in axes that had no curve.
    using FirstPlotFn = std::function<void(const ui::data_sidebar::PlotTarget& target)>;
    void set_on_first_plot(FirstPlotFn fn) { on_first_plot_ = std::move(fn); }

    // The numeric fields of `topic`'s type (empty when unknown).
    const std::vector<std::string>& fields(const std::string& topic);

    // Stable key of a topic name or a field path (64-bit FNV-1a).
    static uint64_t key_for(std::string_view s);

   private:
    struct Topic
    {
        std::string              type;
        uint64_t                 key          = 0;
        bool                     fields_known = false;
        bool                     type_missing = false;   // its package is not installed here
        std::vector<std::string> fields;
    };

    using Topics = std::map<std::string, Topic>;

    static void add_topic(Topics& topics, const std::string& name, const std::string& type);
    // The topics of the open bag, when it is another one than last time.
    void take_bag_topics();
    // `name` in the open bag, else in the live graph; null when neither has it.
    Topic*                          find(const std::string& name);
    Topic*                          find(uint64_t key, std::string* name);
    const std::vector<std::string>& fields(Topic& topic);

    RosCore&      core_;
    RosLivePlots& plots_;
    RosBagPlots*  bag_plots_ = nullptr;
    FirstPlotFn   on_first_plot_;
    Topics        topics_;       // of the live graph
    Topics        bag_topics_;   // of the open bag
    uint64_t      bag_generation_ = 0;
    uint64_t      listener_       = 0;
};

}   // namespace spectra::adapters::ros2
