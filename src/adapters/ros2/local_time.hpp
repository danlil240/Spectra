#pragma once

// Wall-clock times as text, in the time zone of this machine.

#include <cstdint>
#include <ctime>
#include <string>

namespace spectra::adapters::ros2
{

inline std::string local_time_text(int64_t epoch_ns, const char* format)
{
    std::tm           tm{};
    const std::time_t seconds = static_cast<std::time_t>(epoch_ns / 1'000'000'000LL);
#ifdef _WIN32
    localtime_s(&tm, &seconds);
#else
    localtime_r(&seconds, &tm);
#endif
    char text[64];
    return std::string(text, std::strftime(text, sizeof(text), format, &tm));
}

// "14:03:59.250"
inline std::string local_clock_text(int64_t epoch_ns)
{
    const std::string ms = std::to_string(epoch_ns / 1'000'000 % 1000);
    return local_time_text(epoch_ns, "%H:%M:%S.") + std::string(3 - ms.size(), '0') + ms;
}

// "2026-12-24 14:03:59.250 CET"
inline std::string local_date_time_text(int64_t epoch_ns)
{
    return local_time_text(epoch_ns, "%Y-%m-%d ") + local_clock_text(epoch_ns)
           + local_time_text(epoch_ns, " %Z");
}

}   // namespace spectra::adapters::ros2
