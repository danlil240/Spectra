#pragma once

// What a bag recording got from each topic it was asked for, and the text for the topics
// that the bag has nothing of.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace spectra::adapters::ros2
{

struct RecordedTopic
{
    std::string name{};
    uint64_t    messages{0};     // written to the bag
    size_t      publishers{0};   // at the last look, every few seconds
    std::string skipped{};       // why it is not recorded; empty = it is
};

inline size_t count_recorded(std::span<const RecordedTopic> topics)
{
    size_t n = 0;
    for (const RecordedTopic& t : topics)
        n += t.skipped.empty() ? 1 : 0;
    return n;
}

// "No messages from /a, /b and 3 more topics", or empty when every topic had some.
inline std::string silent_topics_text(std::span<const RecordedTopic> topics, size_t max_names = 3)
{
    std::string names;
    size_t      silent = 0;
    for (const RecordedTopic& t : topics)
    {
        if (t.messages > 0)
            continue;
        if (silent++ < max_names)
            names += (names.empty() ? "" : ", ") + t.name;
    }
    if (silent == 0)
        return {};
    if (silent > max_names)
    {
        const size_t more = silent - max_names;
        names += " and " + std::to_string(more) + (more == 1 ? " more topic" : " more topics");
    }
    return "No messages from " + names;
}

}   // namespace spectra::adapters::ros2
