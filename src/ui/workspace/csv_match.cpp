#include "csv_match.hpp"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <system_error>
#include <utility>

#include "binding_resolver.hpp"
#include "core/data_binding.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/figures/figure_manager.hpp"

namespace spectra
{

namespace
{

namespace fs = std::filesystem;

struct Source
{
    std::string              name;
    std::vector<DataBinding> bindings;
};

std::vector<Source> csv_sources_of(const std::vector<std::string>& bindings)
{
    std::vector<Source> out;
    for (const std::string& uri : bindings)
    {
        auto binding = parse_data_binding(uri);
        if (!binding || binding->scheme != BindingScheme::Csv)
            continue;
        auto it =
            std::ranges::find_if(out, [&](const Source& s) { return s.name == binding->source; });
        if (it == out.end())
            it = out.insert(out.end(), {binding->source, {}});
        it->bindings.push_back(std::move(*binding));
    }
    return out;
}

// The first rows of a CSV file: enough for its columns.
class CsvHead
{
   public:
    explicit CsvHead(const std::string& path) : path_(path) {}

    const CsvData& read(const std::string& options)
    {
        const auto it = read_.find(options);
        if (it != read_.end())
            return it->second;
        return read_.emplace(options, parse_csv_head(path_, csv_options_from_text(options)))
            .first->second;
    }

   private:
    std::string                    path_;
    std::map<std::string, CsvData> read_;
};

struct Fit
{
    std::size_t bound = 0;   // bindings it has the columns of
    std::string missing{};   // what the first of the others wants
};

Fit fit_of(CsvHead& head, const Source& source)
{
    Fit out;
    for (const DataBinding& binding : source.bindings)
    {
        const CsvData&    data = head.read(binding.read);
        const std::string why  = data.error.empty() ? missing_in_csv(data, binding) : data.error;
        if (why.empty())
            ++out.bound;
        else if (out.missing.empty())
            out.missing = why;
    }
    return out;
}

}   // namespace

std::vector<CsvMatch> match_csv_files(const std::vector<std::string>& bindings,
                                      const std::vector<std::string>& files)
{
    const std::vector<Source>     sources = csv_sources_of(bindings);
    std::vector<std::vector<Fit>> fits(files.size());
    std::error_code               ec;
    for (std::size_t f = 0; f < files.size(); ++f)
    {
        if (sources.empty() || !fs::is_regular_file(files[f], ec))
            continue;
        CsvHead head(files[f]);
        for (const Source& source : sources)
            fits[f].push_back(fit_of(head, source));
    }

    static constexpr std::size_t NONE = static_cast<std::size_t>(-1);
    std::vector<std::size_t>     file_of(sources.size(), NONE);
    std::vector<std::size_t>     source_of(files.size(), NONE);
    const auto                   same_name = [&](std::size_t f, std::size_t s)
    { return fs::path(files[f]).filename() == fs::path(sources[s].name).filename(); };
    const auto take = [&](std::size_t f, std::size_t s)
    {
        file_of[s]   = f;
        source_of[f] = s;
    };

    // Files that have all columns.  Another file moves to a source that fits it too
    // when that leaves room for this one.
    std::vector<bool>                      tried;
    const std::function<bool(std::size_t)> place = [&](std::size_t f)
    {
        std::vector<std::size_t> order;
        for (std::size_t s = 0; s < fits[f].size(); ++s)
            if (fits[f][s].missing.empty())
                order.push_back(s);
        std::ranges::stable_partition(order, [&](std::size_t s) { return same_name(f, s); });
        for (const std::size_t s : order)
            if (file_of[s] == NONE)
            {
                take(f, s);
                return true;
            }
        for (const std::size_t s : order)
        {
            if (tried[s])
                continue;
            tried[s] = true;
            if (place(file_of[s]))
            {
                take(f, s);
                return true;
            }
        }
        return false;
    };
    for (const bool named : {true, false})
        for (std::size_t f = 0; f < files.size(); ++f)
        {
            bool same = false;
            for (std::size_t s = 0; s < fits[f].size(); ++s)
                same = same || (fits[f][s].missing.empty() && same_name(f, s));
            if (same != named)
                continue;
            tried.assign(sources.size(), false);
            place(f);
        }
    for (std::size_t f = 0; f < files.size(); ++f)
        for (std::size_t s = 0; s < fits[f].size() && source_of[f] == NONE; ++s)
            if (file_of[s] == NONE && fits[f][s].bound > 0)
                take(f, s);

    std::vector<CsvMatch> out;
    for (std::size_t s = 0; s < sources.size(); ++s)
        if (const std::size_t f = file_of[s]; f != NONE)
        {
            const fs::path full = fs::absolute(files[f], ec);
            out.push_back({sources[s].name,
                           ec ? files[f] : full.lexically_normal().string(),
                           fits[f][s].missing});
        }
    std::vector<CsvMatch> ordered;
    while (!out.empty())
    {
        auto next = std::ranges::find_if(
            out,
            [&](const CsvMatch& m)
            {
                const std::string file = fs::path(m.file).generic_string();
                return std::ranges::none_of(
                    out,
                    [&](const CsvMatch& other)
                    { return &other != &m && same_csv_source(other.source, file); });
            });
        if (next == out.end())
            next = out.begin();
        ordered.push_back(std::move(*next));
        out.erase(next);
    }
    return ordered;
}

std::vector<CsvMatch> match_log_files(const std::vector<std::string>& bindings,
                                      const std::vector<std::string>& files)
{
    struct Log
    {
        std::string name;
        bool        ulog = false;
        bool        done = false;
    };
    std::vector<Log> own;
    for (const std::string& uri : bindings)
        if (const auto b = parse_data_binding(uri);
            b && (b->scheme == BindingScheme::Ulog || b->scheme == BindingScheme::Log))
        {
            const bool ulog = b->scheme == BindingScheme::Ulog;
            if (std::ranges::none_of(own,
                                     [&](const Log& l)
                                     { return l.name == b->file && l.ulog == ulog; }))
                own.push_back({b->file, ulog});
        }
    std::vector<Log> given;
    for (const std::string& file : files)
        if (classify_open_file(file) == OpenFileKind::Log)
            given.push_back({fs::path(file).generic_string(), open_file_extension(file) == "ulg"});

    std::vector<CsvMatch> matches;
    const auto            put_in_place = [&](const auto& fits)
    {
        for (Log& to : given)
            for (Log& from : own)
                if (!to.done && !from.done && to.ulog == from.ulog && fits(from.name, to.name))
                {
                    to.done = from.done = true;
                    if (from.name != to.name)
                        matches.push_back({from.name, to.name});
                }
    };
    put_in_place([](const std::string& from, const std::string& to) { return from == to; });
    put_in_place([](const std::string& from, const std::string& to)
                 { return fs::path(from).filename() == fs::path(to).filename(); });
    put_in_place([](const std::string&, const std::string&) { return true; });
    return matches;
}

void use_csv_matches(WorkspaceData& data, const std::vector<CsvMatch>& matches)
{
    for (std::string& followed : data.followed_files)
        if (const auto match = std::ranges::find(matches, followed, &CsvMatch::source);
            match != matches.end())
            followed = fs::path(match->file).generic_string();
    std::vector<WorkspaceData::FigureState*> renamed;
    for (auto& figure : data.figures)
    {
        // As the bindings are now: a file may take the name of another source.
        std::vector<std::optional<DataBinding>> bindings;
        for (const auto& series : figure.series)
            bindings.push_back(parse_data_binding(series.binding));
        std::vector<std::string> sources;   // the files of the series from now on
        const auto               match_of = [&](const std::optional<DataBinding>& b)
        {
            return b && !binding_file(*b).empty()
                       ? std::ranges::find(matches, binding_file(*b), &CsvMatch::source)
                       : matches.end();
        };
        for (const auto& b : bindings)
        {
            const auto match = match_of(b);
            sources.push_back(match != matches.end() ? fs::path(match->file).generic_string()
                              : b                    ? binding_file(*b)
                                                     : std::string());
        }
        for (std::size_t i = 0; i < figure.series.size(); ++i)
        {
            const auto match = match_of(bindings[i]);
            if (match == matches.end())
                continue;
            auto&                    series = figure.series[i];
            std::vector<std::string> beside;
            for (std::size_t k = 0; k < figure.series.size(); ++k)
                if (figure.series[k].axes_index == series.axes_index && !sources[k].empty())
                    beside.push_back(sources[k]);
            const std::string from = binding_file(*bindings[i]);
            const bool        csv  = bindings[i]->scheme == BindingScheme::Csv;
            (csv ? bindings[i]->source : bindings[i]->file) = sources[i];
            series.binding                                  = format_data_binding(*bindings[i]);
            if (fs::path(from).filename() != fs::path(sources[i]).filename())
                series.time_shift = 0.0;
            // The curve of a log need not be named like its field.
            series.name = csv_label_of_file(
                series.name,
                csv ? binding_field(*bindings[i]) : label_without_file(series.name, from),
                from,
                sources[i],
                beside);
            if (std::ranges::find(renamed, &figure) != renamed.end())
                continue;
            if (std::string title =
                    title_after_file_change(figure.custom_tab_title, from, sources[i]);
                !title.empty())
            {
                figure.custom_tab_title = std::move(title);
                renamed.push_back(&figure);
            }
        }
    }
    // Two tabs of one file are told apart by a number.  Those that still wait for theirs do
    // not count: files may take each other's place.
    while (!renamed.empty())
    {
        auto& figure = *renamed.front();
        renamed.erase(renamed.begin());
        figure.custom_tab_title = numbered_title(
            figure.custom_tab_title,
            [&](const std::string& title)
            {
                return std::ranges::any_of(
                    data.figures,
                    [&](const auto& other)
                    {
                        return &other != &figure && other.custom_tab_title == title
                               && std::ranges::find(renamed, &other) == renamed.end();
                    });
            });
    }
}

}   // namespace spectra
