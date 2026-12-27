#pragma once

// LogTexts — a text field of a log as states: each different text once, and for every
// sample the index of its text (LogSeries::names).

#include <cstddef>
#include <limits>
#include <spectra/series_states.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/utf8.hpp"

namespace spectra::logs
{

class LogTexts
{
   public:
    static constexpr std::size_t MAX_DIFFERENT = StateSeries::MAX_PLOTTED_STATES;
    static constexpr std::size_t MAX_LENGTH    = 200;   // bytes

    // The index of the text, NaN for an empty one.
    double add(std::string_view text)
    {
        static constexpr std::string_view BLANK("\0\t\n\v\f\r ", 7);
        const std::size_t                 first = text.find_first_not_of(BLANK);
        if (first == std::string_view::npos || !blocked_.empty())
            return NONE;
        text = text.substr(first, text.find_last_not_of(BLANK) - first + 1);
        if (last_ < names_.size() && raw_ == text)   // as a rule the one before
            return static_cast<double>(last_);
        if (text.size() > MAX_LENGTH)
        {
            blocked_ = "a text of more than " + std::to_string(MAX_LENGTH) + " characters";
            return NONE;
        }
        std::string name       = utf8_valid(text) ? std::string(text) : cp1252_to_utf8(text);
        const auto [it, added] = index_.try_emplace(std::move(name), names_.size());
        if (added)
        {
            if (names_.size() == MAX_DIFFERENT)
            {
                blocked_ =
                    "a text with more than " + std::to_string(MAX_DIFFERENT) + " different values";
                return NONE;
            }
            names_.push_back(it->first);
        }
        raw_  = text;
        last_ = it->second;
        return static_cast<double>(last_);
    }

    // Why the field cannot be shown, "" when it can.  From the first such text on, add()
    // does nothing.
    const std::string& blocked() const { return blocked_; }
    // The different texts, in the order they came.
    const std::vector<std::string>& names() const { return names_; }

   private:
    static constexpr double NONE = std::numeric_limits<double>::quiet_NaN();

    std::vector<std::string>                     names_;
    std::unordered_map<std::string, std::size_t> index_;
    std::string                                  raw_;   // the last text, and its index
    std::size_t                                  last_ = 0;
    std::string                                  blocked_;
};

}   // namespace spectra::logs
