#pragma once

// Which columns of the Topic Monitor table fit the panel.
//
// The topic name is what the table is for, so it is never squeezed: the name column keeps a
// minimum width and every other column is dropped, least useful first, when the panel is too
// narrow to give it that.  The row's action icons (echo, favorite, plot) share the name cell, so
// they are dropped before the name has to shrink below its minimum.  A column the user switched
// off stays off.

namespace spectra::adapters::ros2
{

struct TopicColumnWants
{
    bool type = true;
    bool hz   = true;
    bool pubs = false;
    bool subs = false;
    bool bw   = false;
    bool age  = true;
};

struct TopicColumnPlan
{
    bool type    = true;
    bool hz      = true;
    bool pubs    = false;
    bool subs    = false;
    bool bw      = false;
    bool age     = true;
    bool actions = true;   // the per-row icon buttons inside the name cell
};

// Fixed widths of the non-name columns (pixels), including their cell padding.
inline constexpr float kTopicColHzW   = 70.0f;
inline constexpr float kTopicColAgeW  = 82.0f;
inline constexpr float kTopicColTypeW = 100.0f;
inline constexpr float kTopicColBwW   = 82.0f;
inline constexpr float kTopicColPubsW = 48.0f;
inline constexpr float kTopicColSubsW = 48.0f;

// The name cell: expand arrow, status dot and cell padding, the narrowest readable name, and the
// icon buttons.
inline constexpr float kTopicNameChromeW  = 56.0f;
inline constexpr float kTopicNameMinTextW = 120.0f;
inline constexpr float kTopicActionsW     = 84.0f;
inline constexpr float kTopicNameMinW     = kTopicNameChromeW + kTopicNameMinTextW;

inline TopicColumnPlan plan_topic_columns(float avail_w, const TopicColumnWants& wants)
{
    TopicColumnPlan plan{false, false, false, false, false, false, false};

    float left = avail_w - kTopicNameMinW;
    auto  take = [&left](bool wanted, float cost, bool& out)
    {
        if (wanted && left >= cost)
        {
            out = true;
            left -= cost;
        }
    };

    // Priority: rate and age tell whether a topic is alive, then the type, then the icons that
    // act on the topic, then the rarely used counters.
    take(wants.hz, kTopicColHzW, plan.hz);
    take(wants.age, kTopicColAgeW, plan.age);
    take(wants.type, kTopicColTypeW, plan.type);
    take(true, kTopicActionsW, plan.actions);
    take(wants.bw, kTopicColBwW, plan.bw);
    take(wants.subs, kTopicColSubsW, plan.subs);
    take(wants.pubs, kTopicColPubsW, plan.pubs);
    return plan;
}

// Width the name column ends up with once the planned columns are laid out.
inline float topic_name_column_width(float avail_w, const TopicColumnPlan& plan)
{
    float w = avail_w;
    if (plan.hz)
        w -= kTopicColHzW;
    if (plan.age)
        w -= kTopicColAgeW;
    if (plan.type)
        w -= kTopicColTypeW;
    if (plan.bw)
        w -= kTopicColBwW;
    if (plan.subs)
        w -= kTopicColSubsW;
    if (plan.pubs)
        w -= kTopicColPubsW;
    return w;
}

}   // namespace spectra::adapters::ros2
