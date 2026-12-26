#pragma once

// PX4 events: newer versions log the reason of a failsafe, a refused arming and the like in the
// topic `event`, as a number and packed arguments.  The texts are in the same log: the
// information record metadata_events is an .xz file with a JSON dictionary.
// Format: https://docs.px4.io/main/en/concept/events_interface

#include "adapters/px4/logs/px4_ulog.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace spectra::px4
{

// The texts of the events of one firmware.
class Px4EventDictionary
{
   public:
    // Reads the dictionary.  False, with a reason, when it is damaged.
    bool parse_xz(std::string_view xz, std::string& error);
    bool parse_json(std::string_view json, std::string& error);

    struct Text
    {
        std::string text;    // one line
        std::string group;   // "default", "arming_check", "health", "calibration"
        // Of an arming or health check: the flight modes that need it, one bit for each
        // vehicle_status.nav_state, and which check it is, whatever it measured.
        uint32_t    modes{0};
        std::string check;
        bool        known{false};
    };
    // An event as logged: `id` with the component in its highest byte.  `known` is false when
    // the dictionary does not have it.
    Text describe(uint32_t id, std::span<const uint8_t> arguments) const;

   private:
    struct Enum
    {
        std::string                               type;
        bool                                      bitfield{false};
        std::unordered_map<uint64_t, std::string> entries;
    };
    struct Event
    {
        std::string              group;
        std::string              message;
        std::vector<std::string> types;   // of the arguments: "float", "px4::failsafe_action_t"
        bool                     check{false};
    };
    std::unordered_map<std::string, Enum> enums_;   // "px4::failsafe_action_t"
    std::unordered_map<uint32_t, Event>   events_;
};

// What the Messages tab lists and the plots mark.
struct Px4Messages
{
    std::vector<ULogLogMessage> lines;
    std::string                 problem;   // why the events are not among them; mostly empty
};

// The text messages of the log with its events among them, by time.  A text that only repeats
// an event is left out, and the event has the name of its module.  Of the arming and health
// checks, which PX4 reports all again whenever one changes, only those that are new are listed,
// and only when the flight mode needs them.  A log without a dictionary has its
// text messages, as they are.
Px4Messages px4_messages(const ULogReader& reader);

}   // namespace spectra::px4
