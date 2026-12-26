#include "adapters/px4/logs/px4_csv_export.hpp"

#include "io/logs/ulog_log_reader.hpp"
#include "adapters/px4/logs/px4_derived.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <ostream>
#include <system_error>

namespace spectra::px4
{

namespace
{

bool all_digits(const std::string& s)
{
    return !s.empty()
           && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// "name/2" -> "name[2]"; "name[0]" -> "name"; anything else unchanged.
std::string normalise_topic(const std::string& topic)
{
    std::string name = topic;
    std::string inst;
    const auto  slash = topic.rfind('/');
    if (slash != std::string::npos && all_digits(topic.substr(slash + 1)))
    {
        name = topic.substr(0, slash);
        inst = topic.substr(slash + 1);
    }
    else if (topic.size() > 2 && topic.back() == ']')
    {
        const auto open = topic.rfind('[');
        if (open != std::string::npos
            && all_digits(topic.substr(open + 1, topic.size() - open - 2)))
        {
            name = topic.substr(0, open);
            inst = topic.substr(open + 1, topic.size() - open - 2);
        }
    }
    if (inst.empty())
        return name;
    // Instance numbers are small; strip leading zeros so "01" == "1".
    const unsigned long n = std::strtoul(inst.c_str(), nullptr, 10);
    return n == 0 ? name : name + "[" + std::to_string(n) + "]";
}

std::string csv_cell(const std::string& s)
{
    if (s.find_first_of(",\"\n\r") == std::string::npos)
        return s;
    std::string q = "\"";
    for (char c : s)
    {
        if (c == '"')
            q += '"';
        q += c;
    }
    q += '"';
    return q;
}

std::string known_hint(const logs::LogReader& reader, const std::string& topic)
{
    std::vector<std::string> paths;
    for (const auto& f : reader.fields())
        if (f.topic == topic && !f.text)
            paths.push_back(f.path);
    if (!paths.empty())
    {
        std::string s = "; fields of " + topic + ":";
        for (size_t i = 0; i < paths.size() && i < 8; ++i)
            s += (i ? ", " : " ") + paths[i];
        if (paths.size() > 8)
            s += ", ...";
        return s;
    }

    std::vector<std::string> topics;
    for (const auto& f : reader.fields())
        if (topics.empty() || topics.back() != f.topic)
            topics.push_back(f.topic);
    std::vector<std::string> similar;
    for (const auto& t : topics)
        if (t.find(topic) != std::string::npos || topic.find(t) != std::string::npos)
            similar.push_back(t);
    const auto& shown = similar.empty() ? topics : similar;
    std::string s     = similar.empty() ? "; topics in the log:" : "; similar topics:";
    for (size_t i = 0; i < shown.size() && i < 8; ++i)
        s += (i ? ", " : " ") + shown[i];
    if (shown.size() > 8)
        s += ", ...";
    return s;
}

// ULog times are whole microseconds; comparing doubles that were shifted by a
// time origin needs half a microsecond of slack so 0.1 s still reaches the
// sample logged at 1.1 s with a 1.0 s origin.
constexpr double kTimeTol = 5e-7;

// The shortest text that gives the value back: "0.1" for a float field (it is
// 0.10000000149 as a double), all digits of an integer or a double field.
std::string value_text(double v)
{
    if (std::trunc(v) == v && std::abs(v) < 9007199254740992.0)
        return std::format("{:.0f}", v);
    const float f = static_cast<float>(v);
    return static_cast<double>(f) == v ? std::format("{}", f) : std::format("{}", v);
}

// "name" -> ("name", 0); "name[2]" -> ("name", 2).
std::pair<std::string, uint8_t> split_instance(const std::string& key)
{
    const auto open = key.rfind('[');
    if (open == std::string::npos || key.back() != ']')
        return {key, 0};
    return {key.substr(0, open),
            static_cast<uint8_t>(std::strtoul(key.c_str() + open + 1, nullptr, 10))};
}

std::string instance_key(const std::string& name, uint8_t multi_id)
{
    return multi_id == 0 ? name : name + "[" + std::to_string(multi_id) + "]";
}

bool split_spec(const std::string& spec, std::string& topic, std::string& path, std::string& error)
{
    const auto dot = spec.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 == spec.size())
    {
        error = "'" + spec + "' is not of the form topic.field";
        return false;
    }
    topic = normalise_topic(spec.substr(0, dot));
    path  = spec.substr(dot + 1);
    return true;
}

// The derived signal `topic.path` names, when the log holds all of its inputs.
const DerivedSignalDef* derived_column(const logs::LogReader& reader,
                                       const std::string&     topic,
                                       const std::string&     path)
{
    const auto [name, multi_id] = split_instance(topic);
    const DerivedSignalDef* def = find_derived_signal(name, path);
    if (!def)
        return nullptr;
    for (const auto& in : derived_inputs(*def, multi_id))
        if (!reader.find_number_field(instance_key(in.topic, in.multi_id), in.path))
            return nullptr;
    return def;
}

}   // namespace

std::optional<size_t> px4_resolve_csv_column(const logs::LogReader& reader,
                                             const std::string&     spec,
                                             std::string&           error)
{
    std::string topic;
    std::string path;
    if (!split_spec(spec, topic, path, error))
        return std::nullopt;
    if (const auto idx = reader.find_number_field(topic, path))
        return idx;
    error = "no field '" + path + "' in topic '" + topic + "'" + known_hint(reader, topic);
    return std::nullopt;
}

bool px4_csv_column_known(const logs::LogReader& reader,
                          const std::string&     spec,
                          std::string&           error)
{
    if (px4_resolve_csv_column(reader, spec, error))
        return true;
    std::string topic;
    std::string path;
    std::string ignored;
    if (!split_spec(spec, topic, path, ignored) || !derived_column(reader, topic, path))
        return false;
    error.clear();
    return true;
}

bool px4_read_csv_column(const logs::LogReader& reader,
                         const std::string&     spec,
                         std::vector<double>&   t,
                         std::vector<double>&   v,
                         std::string&           error)
{
    if (const auto idx = px4_resolve_csv_column(reader, spec, error))
    {
        logs::LogSeries series;
        if (!reader.read(*idx, series))
        {
            error = "cannot read '" + spec + "': " + reader.last_error();
            return false;
        }
        t = std::move(series.time);
        v.assign(series.values.begin(), series.values.end());
        error.clear();
        return true;
    }

    std::string topic;
    std::string path;
    std::string ignored;
    if (!split_spec(spec, topic, path, ignored))
        return false;
    const DerivedSignalDef* def = derived_column(reader, topic, path);
    if (!def)
        return false;
    const auto read = [&reader](const std::string&   in_topic,
                                uint8_t              multi_id,
                                const std::string&   in_path,
                                std::vector<double>& ts,
                                std::vector<double>& vs)
    {
        const auto      idx = reader.find_number_field(instance_key(in_topic, multi_id), in_path);
        logs::LogSeries series;
        if (!idx || !reader.read(*idx, series))
            return false;
        ts = std::move(series.time);
        vs.assign(series.values.begin(), series.values.end());
        return true;
    };
    if (!compute_derived_signal(*def, split_instance(topic).second, read, t, v))
    {
        error = "cannot compute '" + spec + "'";
        return false;
    }
    error.clear();
    return true;
}

bool px4_export_csv(const logs::LogReader&     reader,
                    const Px4CsvExportOptions& opts,
                    double                     time_origin_s,
                    std::ostream&              out,
                    Px4CsvExportStats&         stats,
                    std::string&               error)
{
    stats = {};
    std::vector<Px4CsvColumn> cols;
    cols.reserve(opts.columns.size());
    for (const auto& spec : opts.columns)
    {
        Px4CsvColumn c;
        c.name = spec;
        if (!px4_read_csv_column(reader, spec, c.t, c.v, error))
            return false;
        for (double& t : c.t)
            t -= time_origin_s;
        cols.push_back(std::move(c));
    }
    return px4_write_csv(std::move(cols), opts, out, stats, error);
}

bool px4_write_csv(std::vector<Px4CsvColumn>  cols,
                   const Px4CsvExportOptions& opts,
                   std::ostream&              out,
                   Px4CsvExportStats&         stats,
                   std::string&               error)
{
    stats = {};
    if (cols.empty())
    {
        error = "no fields requested";
        return false;
    }
    if (!std::isfinite(opts.resample_hz) || opts.resample_hz < 0.0)
    {
        error = "the resample rate must be a positive number of Hz";
        return false;
    }
    if (opts.t0_s && opts.t1_s && *opts.t0_s > *opts.t1_s)
    {
        error = "--t0 is after --t1";
        return false;
    }

    // Keep the samples inside [t0, t1].
    for (Px4CsvColumn& c : cols)
    {
        const size_t lo =
            opts.t0_s
                ? static_cast<size_t>(
                      std::lower_bound(c.t.begin(), c.t.end(), *opts.t0_s - kTimeTol) - c.t.begin())
                : 0;
        const size_t hi =
            opts.t1_s
                ? static_cast<size_t>(
                      std::upper_bound(c.t.begin(), c.t.end(), *opts.t1_s + kTimeTol) - c.t.begin())
                : c.t.size();
        if (lo > 0 || hi < c.t.size())
        {
            // Resampling holds the last sample before t0, so keep it.
            const size_t keep_from = (opts.resample_hz > 0.0 && lo > 0) ? lo - 1 : lo;
            c.t.erase(c.t.begin() + static_cast<std::ptrdiff_t>(hi), c.t.end());
            c.t.erase(c.t.begin(),
                      c.t.begin() + static_cast<std::ptrdiff_t>(std::min(keep_from, hi)));
            c.v.erase(c.v.begin() + static_cast<std::ptrdiff_t>(hi), c.v.end());
            c.v.erase(c.v.begin(),
                      c.v.begin() + static_cast<std::ptrdiff_t>(std::min(keep_from, hi)));
        }
    }

    // Row times.
    std::vector<double> rows;
    if (opts.resample_hz > 0.0)
    {
        double first = std::numeric_limits<double>::infinity();
        double last  = -std::numeric_limits<double>::infinity();
        for (const auto& c : cols)
            if (!c.t.empty())
            {
                first = std::min(first, c.t.front());
                last  = std::max(last, c.t.back());
            }
        if (opts.t0_s)
            first = *opts.t0_s;
        if (opts.t1_s)
            last = *opts.t1_s;
        if (!std::isfinite(first) || !std::isfinite(last) || last < first)
        {
            error = "no samples in the requested time range";
            return false;
        }
        const double count_d = std::floor((last - first) * opts.resample_hz + 1e-9) + 1.0;
        if (count_d > static_cast<double>(kPx4CsvMaxResampledRows))
        {
            error = "the resampled export would have too many rows; lower --resample or narrow "
                    "--t0/--t1";
            return false;
        }
        const size_t n = static_cast<size_t>(count_d);
        rows.resize(n);
        for (size_t k = 0; k < n; ++k)
            rows[k] = first + static_cast<double>(k) / opts.resample_hz;
    }
    else
    {
        size_t total = 0;
        for (const auto& c : cols)
            total += c.t.size();
        rows.reserve(total);
        for (const auto& c : cols)
            rows.insert(rows.end(), c.t.begin(), c.t.end());
        std::sort(rows.begin(), rows.end());
        rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    }
    if (rows.empty())
    {
        error = "no samples in the requested time range";
        return false;
    }

    // Header.
    out << "time_s";
    for (const auto& c : cols)
        out << ',' << csv_cell(c.name);
    out << '\n';

    // Rows.
    std::vector<size_t> pos(cols.size(), 0);
    for (const double t : rows)
    {
        // No "-0.000000" from the last bit of the origin subtraction.
        out << std::format("{:.6f}", std::abs(t) < kTimeTol ? 0.0 : t);
        for (size_t i = 0; i < cols.size(); ++i)
        {
            const Px4CsvColumn& c = cols[i];
            size_t&             p = pos[i];
            out << ',';
            if (opts.resample_hz > 0.0)
            {
                while (p + 1 < c.t.size() && c.t[p + 1] <= t + kTimeTol)
                    ++p;
                if (!c.t.empty() && c.t[p] <= t + kTimeTol)
                    out << value_text(c.v[p]);
            }
            else
            {
                while (p < c.t.size() && c.t[p] < t)
                    ++p;
                if (p < c.t.size() && c.t[p] == t)
                {
                    // Several samples at one time: the last one wins.
                    while (p + 1 < c.t.size() && c.t[p + 1] == t)
                        ++p;
                    out << value_text(c.v[p]);
                }
            }
        }
        out << '\n';
    }
    if (!out)
    {
        error = "write failed";
        return false;
    }
    stats.rows    = rows.size();
    stats.columns = cols.size();
    return true;
}

bool px4_close_csv(std::ofstream& file, const std::string& path, bool written, std::string& error)
{
    // The end of the file, or all of a small one, is only written now.
    file.close();
    if (written && file)
        return true;
    if (written)
        error = "write failed: " + path;
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec))
        std::filesystem::remove(path, ec);
    return false;
}

int px4_export_csv_file(const std::string&         ulog_path,
                        const std::string&         csv_path,
                        const Px4CsvExportOptions& opts,
                        std::ostream&              err)
{
    logs::ULogLogReader reader;
    if (!reader.open(ulog_path))
    {
        err << "spectra-px4: cannot open '" << ulog_path << "': " << reader.last_error() << '\n';
        return 1;
    }

    // Fail on a bad field name before creating the file.
    for (const auto& spec : opts.columns)
    {
        std::string e;
        if (!px4_csv_column_known(reader, spec, e))
        {
            err << "spectra-px4: " << e << '\n';
            return 1;
        }
    }

    const double origin = opts.boot_time ? 0.0 : reader.ulog().metadata().start_time_sec();

    std::ofstream file(csv_path, std::ios::binary | std::ios::trunc);
    if (!file)
    {
        err << "spectra-px4: cannot write '" << csv_path << "'\n";
        return 1;
    }
    Px4CsvExportStats stats;
    std::string       error;
    const bool        ok = px4_export_csv(reader, opts, origin, file, stats, error);
    if (!px4_close_csv(file, csv_path, ok, error))
    {
        err << "spectra-px4: " << error << '\n';
        return 1;
    }
    err << "spectra-px4: wrote " << stats.rows << " rows x " << stats.columns << " fields to "
        << csv_path << '\n';
    const auto& meta = reader.ulog().metadata();
    if (meta.damaged())
        err << "spectra-px4: warning: " << meta.damage_summary() << '\n';
    return 0;
}

}   // namespace spectra::px4
