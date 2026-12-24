#pragma once

#include <format>
#include <optional>
#include <string>

namespace spectra::adapters::ros2
{

enum class DisplayStatus
{
    Disabled,
    Ok,
    Warn,
    Error,
};

// What a topic display knows about itself in one update.  Several things can be wrong at
// once; display_state() picks the one to show.
struct DisplayFacts
{
    // Of the subscription.
    std::string           subscription_problem;   // why there is none, empty = subscribed
    bool                  wrong_type{false};      // ... because of the type of the topic
    std::optional<double> silent_for;             // seconds without a message, when overdue
    uint64_t              messages{0};            // received since it was made
    std::string           message_problem;        // the last message was not taken in
    bool                  bag_mode{false};        // messages come from a bag

    // Of the data.
    bool        has_data{false};
    std::string expected;               // "point cloud", for "no point cloud received"
    std::string summary;                // of the data, "1200 pts"
    std::string data_problem;           // the message cannot be shown, or not as it should
    bool        data_unusable{false};   // it cannot be shown at all
    std::string pose_problem;           // its frame has no transform
};

struct DisplayState
{
    DisplayStatus status{DisplayStatus::Ok};
    std::string   text;
};

// The worst first: what stops new messages, then what stops this one from being shown.
inline DisplayState display_state(const DisplayFacts& facts)
{
    if (facts.wrong_type)
        return {DisplayStatus::Error, facts.subscription_problem};
    if (!facts.message_problem.empty())
        return {DisplayStatus::Error, facts.message_problem};
    if (!facts.has_data)
    {
        if (facts.bag_mode)
            return {DisplayStatus::Warn, "No " + facts.expected + " in the bag up to here"};
        if (!facts.subscription_problem.empty())
            return {DisplayStatus::Warn, facts.subscription_problem};
        return {DisplayStatus::Warn, "Subscribed, no " + facts.expected + " received"};
    }
    if (facts.data_unusable)
        return {DisplayStatus::Error, facts.data_problem};
    if (!facts.pose_problem.empty())
        return {DisplayStatus::Warn, facts.pose_problem};
    if (!facts.data_problem.empty())
        return {DisplayStatus::Warn, facts.data_problem};
    if (facts.silent_for)
        return {DisplayStatus::Warn,
                std::format("No data for {:.0f} s ({})", *facts.silent_for, facts.summary)};
    return {DisplayStatus::Ok, facts.summary};
}

}   // namespace spectra::adapters::ros2
