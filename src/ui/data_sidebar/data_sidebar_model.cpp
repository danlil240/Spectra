// data_sidebar_model.cpp — Data sidebar state, filtering and actions.

#include "ui/data_sidebar/data_sidebar_model.hpp"

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include <algorithm>
#include <iterator>
#include <cctype>
#include <cstring>

namespace spectra::ui::data_sidebar
{

namespace
{

char lower(char c)
{
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool contains_ci(std::string_view hay, std::string_view needle)
{
    if (needle.empty())
        return true;
    if (needle.size() > hay.size())
        return false;
    const auto it = std::search(hay.begin(),
                                hay.end(),
                                needle.begin(),
                                needle.end(),
                                [](char a, char b) { return lower(a) == lower(b); });
    return it != hay.end();
}

bool is_space(char c)
{
    return std::isspace(static_cast<unsigned char>(c)) != 0;
}

bool is_container(RowKind k)
{
    return k == RowKind::Provider || k == RowKind::Source || k == RowKind::Group;
}

}   // namespace

bool field_matches_query(std::string_view source_name,
                         const DataField& field,
                         std::string_view query)
{
    std::string hay;
    hay.reserve(source_name.size() + field.group.size() + field.name.size() + 2);
    hay.append(source_name).append("/").append(field.group).append("/").append(field.name);

    size_t i = 0;
    while (i < query.size())
    {
        while (i < query.size() && is_space(query[i]))
            ++i;
        size_t j = i;
        while (j < query.size() && !is_space(query[j]))
            ++j;
        if (j > i && !contains_ci(hay, query.substr(i, j - i)))
            return false;
        i = j;
    }
    return true;
}

// ─── Providers ───────────────────────────────────────────────────────────────

DataProvider* DataSidebarModel::add_provider(std::unique_ptr<DataProvider> provider)
{
    if (!provider)
        return nullptr;
    providers_.push_back(std::move(provider));
    sources_.emplace_back();
    return providers_.back().get();
}

bool DataSidebarModel::remove_provider(DataProvider* provider)
{
    const auto it = std::find_if(providers_.begin(),
                                 providers_.end(),
                                 [provider](const std::unique_ptr<DataProvider>& p)
                                 { return p.get() == provider; });
    if (!provider || it == providers_.end())
        return false;
    const auto index = static_cast<size_t>(it - providers_.begin());
    providers_.erase(it);
    sources_.erase(sources_.begin() + static_cast<std::ptrdiff_t>(index));
    rebuild_rows();
    const bool selection_left =
        std::any_of(rows_.begin(),
                    rows_.end(),
                    [this](const DataRow& r) { return r.id == selected_id_; });
    if (!selection_left)
    {
        selected_ = -1;
        selected_id_.clear();
    }
    return true;
}

DataProvider* DataSidebarModel::provider(size_t index) const
{
    return index < providers_.size() ? providers_[index].get() : nullptr;
}

DataProvider* DataSidebarModel::find_provider(std::string_view id) const
{
    for (const auto& p : providers_)
    {
        if (p->id() == id)
            return p.get();
    }
    return nullptr;
}

const std::vector<DataSource>& DataSidebarModel::sources(size_t provider) const
{
    static const std::vector<DataSource> kEmpty;
    return provider < sources_.size() ? sources_[provider] : kEmpty;
}

void DataSidebarModel::refresh()
{
    // Runs twice a second while the sidebar is open: the search and the rows
    // are done again only for a list that changed.
    bool                    changed = false;
    std::vector<DataSource> now;
    for (size_t i = 0; i < providers_.size(); ++i)
    {
        now.clear();
        providers_[i]->list_sources(now);
        // The hint of a provider without sources may change on its own.
        changed = changed || now.empty() || now != sources_[i];
        std::swap(sources_[i], now);
    }
    drop_dead_series();
    adopt_found_series();
    if (changed)
        rebuild_rows();
}

// ─── Search ──────────────────────────────────────────────────────────────────

bool DataSidebarModel::filtering() const
{
    return std::any_of(query_.begin(), query_.end(), [](char c) { return !is_space(c); });
}

void DataSidebarModel::set_query(std::string query)
{
    if (query == query_)
        return;
    query_ = std::move(query);
    rebuild_rows();
    // Typing then Enter plots the first match.
    if (filtering()
        && (selected_ < 0 || rows_[static_cast<size_t>(selected_)].kind != RowKind::Field))
        select_first_field();
}

// ─── Rows ────────────────────────────────────────────────────────────────────

bool DataSidebarModel::is_expanded(const std::string& id, bool default_expanded) const
{
    if (filtering())
        return true;
    const auto it = expanded_.find(id);
    return it != expanded_.end() ? it->second : default_expanded;
}

void DataSidebarModel::set_expanded(const std::string& row_id, bool expanded)
{
    expanded_[row_id] = expanded;
    rebuild_rows();
}

void DataSidebarModel::toggle_expanded(size_t row)
{
    if (row >= rows_.size() || !is_container(rows_[row].kind) || filtering())
        return;
    set_expanded(rows_[row].id, !rows_[row].expanded);
}

void DataSidebarModel::rebuild_rows()
{
    rows_.clear();
    match_count_      = 0;
    field_count_      = 0;
    source_count_     = 0;
    const bool filter = filtering();

    for (size_t p = 0; p < providers_.size(); ++p)
    {
        const DataProvider&            prov = *providers_[p];
        const std::vector<DataSource>& srcs = sources_[p];

        // Matching flags per field, and counts per source.
        std::vector<std::vector<char>> match(srcs.size());
        std::vector<size_t>            src_matches(srcs.size(), 0);
        size_t                         prov_matches = 0;
        for (size_t s = 0; s < srcs.size(); ++s)
        {
            match[s].resize(srcs[s].fields.size(), 0);
            for (size_t f = 0; f < srcs[s].fields.size(); ++f)
            {
                const bool m = field_matches_query(srcs[s].name, srcs[s].fields[f], query_);
                match[s][f]  = m ? 1 : 0;
                if (m)
                    ++src_matches[s];
            }
            prov_matches += src_matches[s];
            field_count_ += srcs[s].fields.size();
        }
        source_count_ += srcs.size();
        match_count_ += prov_matches;

        if (filter && prov_matches == 0)
            continue;

        const std::string prov_id = std::string("p:") + std::string(prov.id());
        DataRow           prow;
        prow.kind     = RowKind::Provider;
        prow.depth    = 0;
        prow.provider = p;
        prow.id       = prov_id;
        prow.label    = std::string(prov.title());
        prow.count    = filter ? prov_matches : [&]
        {
            size_t n = 0;
            for (const auto& s : srcs)
                n += s.fields.size();
            return n;
        }();
        prow.expanded = is_expanded(prov_id, true);
        rows_.push_back(prow);
        if (!prow.expanded)
            continue;

        if (srcs.empty())
        {
            DataRow e;
            e.kind     = RowKind::Empty;
            e.depth    = 1;
            e.provider = p;
            e.id       = prov_id + "/empty";
            e.label    = prov.empty_hint();
            rows_.push_back(std::move(e));
            continue;
        }

        for (size_t s = 0; s < srcs.size(); ++s)
        {
            const DataSource& src = srcs[s];
            if (filter && src_matches[s] == 0)
                continue;
            const std::string src_id = prov_id + "/s:" + std::to_string(src.key);
            DataRow           srow;
            srow.kind     = RowKind::Source;
            srow.depth    = 1;
            srow.provider = p;
            srow.source   = s;
            srow.id       = src_id;
            srow.label    = src.name;
            srow.detail   = src.detail;
            srow.count    = filter ? src_matches[s] : src.fields.size();
            srow.expanded = is_expanded(src_id, true);
            rows_.push_back(srow);
            if (!srow.expanded)
                continue;

            size_t f = 0;
            while (f < src.fields.size())
            {
                const std::string& group = src.fields[f].group;
                if (group.empty())
                {
                    if (!filter || match[s][f])
                    {
                        DataRow frow;
                        frow.kind     = RowKind::Field;
                        frow.depth    = 2;
                        frow.provider = p;
                        frow.source   = s;
                        frow.field    = f;
                        frow.id       = src_id + "/f:" + std::to_string(src.fields[f].key);
                        frow.label    = src.fields[f].name;
                        frow.detail   = src.fields[f].detail;
                        rows_.push_back(std::move(frow));
                    }
                    ++f;
                    continue;
                }

                // A run of fields sharing this group.
                size_t end = f;
                size_t n   = 0;
                while (end < src.fields.size() && src.fields[end].group == group)
                {
                    if (!filter || match[s][end])
                        ++n;
                    ++end;
                }
                if (n > 0)
                {
                    const std::string grp_id = src_id + "/g:" + group;
                    DataRow           grow;
                    grow.kind     = RowKind::Group;
                    grow.depth    = 2;
                    grow.provider = p;
                    grow.source   = s;
                    grow.field    = f;
                    grow.id       = grp_id;
                    grow.label    = group;
                    grow.count    = n;
                    grow.expanded = is_expanded(grp_id, false);
                    rows_.push_back(grow);
                    if (grow.expanded)
                    {
                        for (size_t k = f; k < end; ++k)
                        {
                            if (filter && !match[s][k])
                                continue;
                            DataRow frow;
                            frow.kind     = RowKind::Field;
                            frow.depth    = 3;
                            frow.provider = p;
                            frow.source   = s;
                            frow.field    = k;
                            frow.id       = src_id + "/f:" + std::to_string(src.fields[k].key);
                            frow.label    = src.fields[k].name;
                            frow.detail   = src.fields[k].detail;
                            rows_.push_back(std::move(frow));
                        }
                    }
                }
                f = end;
            }
        }
    }

    // Keep the selection on the same row id when it is still visible.
    selected_ = -1;
    if (!selected_id_.empty())
    {
        for (size_t i = 0; i < rows_.size(); ++i)
        {
            if (rows_[i].id == selected_id_)
            {
                selected_ = static_cast<int>(i);
                break;
            }
        }
    }
}

// ─── Selection ───────────────────────────────────────────────────────────────

void DataSidebarModel::select(size_t row)
{
    if (row >= rows_.size() || rows_[row].kind == RowKind::Empty)
        return;
    selected_    = static_cast<int>(row);
    selected_id_ = rows_[row].id;
}

void DataSidebarModel::clear_selection()
{
    selected_ = -1;
    selected_id_.clear();
}

void DataSidebarModel::select_first_field()
{
    for (size_t i = 0; i < rows_.size(); ++i)
    {
        if (rows_[i].kind == RowKind::Field)
        {
            select(i);
            return;
        }
    }
}

void DataSidebarModel::move_selection(int delta)
{
    if (rows_.empty() || delta == 0)
        return;
    const int n = static_cast<int>(rows_.size());
    if (selected_ < 0)
    {
        // First press selects the first (down) or last (up) selectable row.
        const int start = delta > 0 ? 0 : n - 1;
        const int step  = delta > 0 ? 1 : -1;
        for (int i = start; i >= 0 && i < n; i += step)
        {
            if (rows_[static_cast<size_t>(i)].kind != RowKind::Empty)
            {
                select(static_cast<size_t>(i));
                return;
            }
        }
        return;
    }

    const int step  = delta > 0 ? 1 : -1;
    int       left  = delta > 0 ? delta : -delta;
    int       i     = selected_;
    int       found = selected_;
    while (left > 0)
    {
        i += step;
        if (i < 0 || i >= n)
            break;
        if (rows_[static_cast<size_t>(i)].kind == RowKind::Empty)
            continue;
        found = i;
        --left;
    }
    select(static_cast<size_t>(found));
}

void DataSidebarModel::expand_selected()
{
    if (selected_ < 0)
        return;
    const DataRow& row = rows_[static_cast<size_t>(selected_)];
    if (!is_container(row.kind))
        return;
    if (!row.expanded)
    {
        set_expanded(row.id, true);
        return;
    }
    // Already open: step to the first child.
    const size_t next = static_cast<size_t>(selected_) + 1;
    if (next < rows_.size() && rows_[next].depth > row.depth && rows_[next].kind != RowKind::Empty)
        select(next);
}

void DataSidebarModel::collapse_selected()
{
    if (selected_ < 0)
        return;
    const DataRow& row = rows_[static_cast<size_t>(selected_)];
    if (is_container(row.kind) && row.expanded && !filtering())
    {
        set_expanded(row.id, false);
        return;
    }
    // Step to the parent row.
    for (int i = selected_ - 1; i >= 0; --i)
    {
        if (rows_[static_cast<size_t>(i)].depth < row.depth)
        {
            select(static_cast<size_t>(i));
            return;
        }
    }
}

PlotResult DataSidebarModel::activate_selected()
{
    if (selected_ < 0)
        return {false, "Nothing selected"};
    const size_t row = static_cast<size_t>(selected_);
    if (rows_[row].kind == RowKind::Field)
        return plot_row(row);
    toggle_expanded(row);
    return {true, {}};
}

// ─── Actions ─────────────────────────────────────────────────────────────────

void DataSidebarModel::set_status(std::string message, bool error)
{
    status_       = std::move(message);
    status_error_ = error;
    ++status_serial_;
}

PlotResult DataSidebarModel::plot_row(size_t row)
{
    return plot_row(row, current_target());
}

PlotResult DataSidebarModel::plot_row(size_t row, const PlotTarget& target)
{
    if (row >= rows_.size() || rows_[row].kind != RowKind::Field)
        return {false, "Not a field"};
    const DataRow&    r     = rows_[row];
    const DataSource& src   = sources_[r.provider][r.source];
    const DataField&  field = src.fields[r.field];
    return plot_field(r.provider, src.key, field.key, target);
}

PlotResult DataSidebarModel::plot_row_as(size_t row, PlotKind kind)
{
    plot_as_kind_ = kind;
    PlotResult r  = plot_row(row);
    plot_as_kind_ = PlotKind::Line;
    return r;
}

PlotResult DataSidebarModel::plot_in(PlotPlace place, const PlotFn& plot)
{
    if (!place_fn_)
        return {false, "No place for a new plot"};
    PlotResult result = place_fn_(place, plot);
    // A placer that did not get to plot (e.g. a 3D figure) still reports.
    if (!result.ok && !result.message.empty())
        set_status(result.message, true);
    return result;
}

PlotResult DataSidebarModel::plot_row_in(size_t row, PlotPlace place)
{
    if (row >= rows_.size() || rows_[row].kind != RowKind::Field)
        return {false, "Not a field"};
    if (!place_fn_)
        return plot_row(row);
    return plot_in(place, [this, row](const PlotTarget& t) { return plot_row(row, t); });
}

PlotResult DataSidebarModel::plot_same_fields(size_t row, PlotPlace place)
{
    if (row >= rows_.size() || rows_[row].kind != RowKind::Field)
        return {false, "Not a field"};
    const size_t      provider = rows_[row].provider;
    const DataSource& src      = sources_[provider][rows_[row].source];
    const DataField&  field    = src.fields[rows_[row].field];
    const std::string name     = field.name;
    const auto        same     = providers_[provider]->same_fields(src.key, field.key);
    return plot_in(
        place,
        [&](const PlotTarget& target)
        {
            if (before_plot_)
                before_plot_();
            PlotResult all{false, "Could not plot " + name};
            size_t     count = 0;
            for (const auto& [source_key, field_key] : same)
            {
                const PlotResult one =
                    providers_[provider]->plot_field(source_key, field_key, target);
                if (!one.ok)
                    continue;
                ++count;
                all = one;
                if (one.series && series_alive_)
                    plotted_.push_back(
                        {provider, source_key, field_key, one.series, target.axes, {}, 0});
            }
            if (after_plot_)
                after_plot_(all);
            if (all.ok)
                all.message = "Plotted " + name + " of " + std::to_string(count) + " files";
            set_status(all.message, !all.ok);
            return all;
        });
}

PlotResult DataSidebarModel::plot_field(size_t            provider,
                                        uint64_t          source_key,
                                        uint64_t          field_key,
                                        const PlotTarget& target)
{
    PlotResult result;
    if (before_plot_)
        before_plot_();
    if (provider >= providers_.size())
        result = {false, "Unknown data source"};
    else
        result = providers_[provider]->plot_field(source_key, field_key, target);
    if (result.message.empty())
        result.message = result.ok ? "Plotted" : "Could not plot that field";
    if (result.ok && result.series && plot_as_kind_ != PlotKind::Line && plot_as_)
    {
        std::string why;
        if (Series* made = plot_as_(target.axes, result.series, plot_as_kind_, &why))
        {
            result.series = made;
            result.message += std::string(" as ") + plot_kind_name(plot_as_kind_);
        }
        else
        {
            result.message += " as a line";
            if (!why.empty())
                result.message += ": " + why;
        }
    }
    if (after_plot_)
        after_plot_(result);
    set_status(result.message, !result.ok);
    if (result.ok && result.series && series_alive_)
        plotted_.push_back({provider, source_key, field_key, result.series, target.axes, {}, 0});
    return result;
}

void DataSidebarModel::set_series_hooks(SeriesAliveFn alive, SeriesRemoveFn remove)
{
    series_alive_  = std::move(alive);
    series_remove_ = std::move(remove);
    if (!series_alive_)
        plotted_.clear();
}

void DataSidebarModel::set_figure_hooks(ShownFigureFn shown, SeriesPlaceFn place, SeriesAtFn at)
{
    shown_figure_ = std::move(shown);
    series_place_ = std::move(place);
    series_at_    = std::move(at);
}

void DataSidebarModel::drop_dead_series()
{
    size_t away = 0;
    for (size_t i = plotted_.size(); i-- > 0;)
    {
        Plotted& p     = plotted_[i];
        bool     alive = p.series && series_alive_ && series_alive_(p.series);
        if (alive && series_place_)
            p.place = series_place_(p.series);
        if (!alive && series_at_ && p.place.node != 0)
        {
            if (const auto [owner, series] = series_at_(p.place); series && !is_tracked(series))
            {
                p.series  = series;
                p.owner   = owner;
                p.leaving = 0;
                alive     = true;
            }
            else if (++away <= KEEP_AWAY)
                continue;
        }
        if (!alive)
            plotted_.erase(plotted_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

bool DataSidebarModel::is_shown(const Plotted& p) const
{
    if (!p.series || p.series->instance_id() == p.leaving)
        return false;
    return !shown_figure_ || !series_place_ || series_place_(p.series).figure == shown_figure_();
}

bool DataSidebarModel::is_tracked(const Series* series) const
{
    return std::any_of(plotted_.begin(),
                       plotted_.end(),
                       [series](const Plotted& p) { return p.series == series; });
}

void DataSidebarModel::adopt_found_series(size_t provider, uint64_t source_key, uint64_t field_key)
{
    if (!series_find_ || !series_alive_ || provider >= providers_.size()
        || plotted_series(provider, source_key, field_key))
        return;
    const std::string binding = providers_[provider]->field_binding(source_key, field_key);
    if (binding.empty())
        return;
    const auto [owner, series] = series_find_(binding);
    if (series && !is_tracked(series))
        plotted_.push_back({provider, source_key, field_key, series, owner, {}, 0});
}

void DataSidebarModel::adopt_found_series()
{
    if (!series_find_ || !series_alive_)
        return;
    for (size_t p = 0; p < providers_.size() && p < sources_.size(); ++p)
    {
        for (const DataSource& src : sources_[p])
        {
            for (const DataField& f : src.fields)
            {
                if (!f.disabled)
                    adopt_found_series(p, src.key, f.key);
            }
        }
    }
}

const Series* DataSidebarModel::plotted_series(size_t   provider,
                                               uint64_t source_key,
                                               uint64_t field_key) const
{
    for (auto it = plotted_.rbegin(); it != plotted_.rend(); ++it)
    {
        if (it->provider == provider && it->source_key == source_key && it->field_key == field_key
            && is_shown(*it))
            return it->series;
    }
    return nullptr;
}

const Series* DataSidebarModel::plotted_series(size_t row) const
{
    if (plotted_.empty() || row >= rows_.size() || rows_[row].kind != RowKind::Field)
        return nullptr;
    const DataRow&    r   = rows_[row];
    const DataSource& src = sources_[r.provider][r.source];
    return plotted_series(r.provider, src.key, src.fields[r.field].key);
}

PlotResult DataSidebarModel::toggle_row(size_t row)
{
    if (row >= rows_.size() || rows_[row].kind != RowKind::Field)
        return {false, "Not a field"};
    drop_dead_series();
    const DataRow&    r     = rows_[row];
    const DataSource& src   = sources_[r.provider][r.source];
    const DataField&  field = src.fields[r.field];
    // A series plotted another way (the Column Picker) counts as plotted.
    adopt_found_series(r.provider, src.key, field.key);
    for (auto it = plotted_.rbegin(); it != plotted_.rend(); ++it)
    {
        if (it->provider != r.provider || it->source_key != src.key || it->field_key != field.key
            || !is_shown(*it))
            continue;
        if (!series_remove_)
            break;
        // The host may take it off the plot at the end of the frame.
        it->leaving = it->series->instance_id();
        series_remove_(it->owner, it->series);
        // The removal gave it its node ID, by which undo is recognised.
        if (it->series && series_place_)
            it->place = series_place_(it->series);
        PlotResult result{true, "Removed " + field.name + " from the plot"};
        set_status(result.message, false);
        return result;
    }
    return plot_row(row);
}

PlotResult DataSidebarModel::plot_payload(const DataFieldDragPayload& payload,
                                          const PlotTarget&           target)
{
    return plot_field(payload.provider_index, payload.source_key, payload.field_key, target);
}

DragPayload DataSidebarModel::drag_payload(size_t row) const
{
    if (row >= rows_.size() || rows_[row].kind != RowKind::Field)
        return {};
    const DataRow&    r     = rows_[row];
    const DataSource& src   = sources_[r.provider][r.source];
    const DataField&  field = src.fields[r.field];
    DragPayload       out   = providers_[r.provider]->drag_payload(src.key, field.key);
    if (!out.empty())
        return out;

    DataFieldDragPayload p;
    p.provider_index = static_cast<uint32_t>(r.provider);
    p.source_key     = src.key;
    p.field_key      = field.key;
    out.type         = DATA_FIELD_DRAG_TYPE;
    out.data.resize(sizeof(p));
    std::memcpy(out.data.data(), &p, sizeof(p));
    return out;
}

}   // namespace spectra::ui::data_sidebar
