#pragma once

// Time zones of date axes: how far the wall clock is from UTC at a time, with
// daylight saving.  A zone is "UTC", a fixed offset ("+02:00") or a name of the
// time zone database ("Europe/Berlin").
//
// The database is the system's: /usr/share/zoneinfo on Linux and macOS, the one
// of std::chrono with MSVC.  (libc++ and older libstdc++ have no
// std::chrono::time_zone, so the files are read here.)  Elsewhere only UTC and
// fixed offsets are known.

#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

class Figure;

class TimeZone
{
   public:
    /// The zone @p name, or nullptr when this computer does not know it.  Zones
    /// are never destroyed.  Any thread.
    static const TimeZone* find(std::string_view name);

    /// The zone to draw a figure in whose Figure::time_zone() is @p name:
    /// nullptr for "" (times as they are in the data, without a sign of a
    /// zone), UTC when this computer does not know the name.
    static const TimeZone* of_figure(std::string_view name);

    /// Name of this computer's zone, or its offset now ("+02:00") when that is
    /// all it tells.
    static std::string local_name();

    /// Names to choose from, sorted, without UTC.
    static const std::vector<std::string>& names();

    /// Seconds east of UTC at epoch seconds @p t.
    int offset(double t) const;
    /// The wall clock at @p t, as the epoch seconds at which UTC shows the same.
    double to_wall(double t) const { return t + offset(t); }
    /// The first time at which the wall clock shows @p wall, or passes it where
    /// the clock is put forward.
    double from_wall(double wall) const;
    /// Whether the wall clock shows the same at another time near @p t: the
    /// hour before and the hour after it is put back.
    bool repeats(double t) const;
    /// The times after @p lo and up to @p hi at which the offset changes.
    std::vector<double> changes(double lo, double hi) const;

    /// What an axis over [@p lo, @p hi] says about its zone: "UTC+2", "UTC+2/+3"
    /// when the clock changes in it.
    std::string label(double lo, double hi) const;

   private:
    struct Change
    {
        double at     = 0.0;
        int    offset = 0;   // from then on
    };
    explicit TimeZone(int first_offset) : first_offset_(first_offset) {}

    static const TimeZone* load(const std::string& name);

    size_t index_after(double t) const;   // of the first change after t
    int    offset_before(size_t i) const { return i == 0 ? first_offset_ : changes_[i - 1].offset; }

    int                 first_offset_ = 0;
    std::vector<Change> changes_;   // sorted; each one changes the offset
};

/// "UTC", "UTC+2", "UTC-9:30".
std::string utc_offset_label(int seconds);

/// Settings > UI Defaults > Time zone: what use_default_time_zone() gives a figure,
/// "local" for that of this computer.  "UTC" until it is set.  UI thread.
void set_default_time_zone(std::string name);

/// To call before a plot gets data whose x is known to be Unix time (numbers, texts
/// with a zone, live samples): gives @p fig the default zone.  A figure keeps the zone
/// it has, and one with date axes but no zone stays without: its times may be those of
/// any place.
void use_default_time_zone(Figure& fig);

}   // namespace spectra
