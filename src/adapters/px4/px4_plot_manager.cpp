#include "px4_plot_manager.hpp"

#include "io/logs/ulog_log_reader.hpp"

#include <algorithm>
#include <charconv>

namespace spectra::adapters::px4
{

namespace
{

// The ULogReader / ULogLogReader topic key of one instance: "name" for
// instance 0, "name[N]" for the others.
std::string ulog_key(const std::string& topic, uint8_t multi_id)
{
    return multi_id == 0 ? topic : topic + "[" + std::to_string(multi_id) + "]";
}

std::string field_path(const std::string& field, int array_idx)
{
    return array_idx >= 0 ? field + "[" + std::to_string(array_idx) + "]" : field;
}

}   // namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

Px4PlotManager::Px4PlotManager()  = default;
Px4PlotManager::~Px4PlotManager() = default;

// ---------------------------------------------------------------------------
// load_ulog
// ---------------------------------------------------------------------------

void Px4PlotManager::load_ulog(const ULogReader& reader)
{
    ulog_  = &reader;
    index_ = std::make_unique<logs::ULogLogReader>();
    index_->attach(reader);
    // Refresh all existing fields with new data.
    for (auto& f : fields_)
        refresh_ulog_field(f);
    bump_revision();
}

// ---------------------------------------------------------------------------
// clear
// ---------------------------------------------------------------------------

void Px4PlotManager::clear()
{
    fields_.clear();
    ulog_ = nullptr;
    index_.reset();
    // The bridge stays attached: it belongs to the app shell, and dropping it
    // here would silence live plots after an unrelated failed ULog open.
    bump_revision();
}

// ---------------------------------------------------------------------------
// poll (real-time mode)
// ---------------------------------------------------------------------------

void Px4PlotManager::poll()
{
    if (!bridge_)
        return;

    // Fields on the same channel with the same cursor share one drain.
    std::vector<TelemetryMessage> msgs;
    std::vector<char>             done(fields_.size(), 0);
    bool                          changed = false;
    for (size_t i = 0; i < fields_.size(); ++i)
    {
        if (done[i] || !fields_[i].live)
            continue;

        const std::string topic  = fields_[i].topic;
        const uint64_t    cursor = fields_[i].live_cursor;
        uint64_t          next   = cursor;
        msgs.clear();
        bridge_->channel_read_since(topic, next, msgs);

        for (size_t j = i; j < fields_.size(); ++j)
        {
            PlotField& f = fields_[j];
            if (done[j] || !f.live || f.topic != topic || f.live_cursor != cursor)
                continue;
            done[j] = 1;
            if (msgs.empty())
                continue;
            append_live_samples(f, msgs);
            f.live_cursor = next;
            changed       = true;
        }
    }

    if (changed)
        bump_revision();
}

void Px4PlotManager::append_live_samples(PlotField& f, const std::vector<TelemetryMessage>& msgs)
{
    size_t added = 0;
    for (const auto& msg : msgs)
    {
        for (const auto& tf : msg.fields)
        {
            if (tf.name != f.field)
                continue;
            const float v = static_cast<float>(tf.value);
            f.times.push_back(msg.time_s);
            f.values.push_back(v);
            f.pending_times.push_back(msg.time_s);
            f.pending_values.push_back(v);
            ++added;
            break;
        }
    }
    if (added == 0)
        return;
    live_samples_appended_ += added;

    // Keep one history window: drop the samples older than the newest minus it.
    const double cutoff = f.times.back() - time_window_s_;
    const auto   first  = std::lower_bound(f.times.begin(), f.times.end(), cutoff);
    const auto   drop   = static_cast<ptrdiff_t>(first - f.times.begin());
    if (drop > 0)
    {
        f.times.erase(f.times.begin(), first);
        f.values.erase(f.values.begin(), f.values.begin() + drop);
    }
    f.pending_keep_from = cutoff;

    // Samples nobody took before they left the window are not worth delivering.
    const auto pfirst = std::lower_bound(f.pending_times.begin(), f.pending_times.end(), cutoff);
    const auto pdrop  = static_cast<ptrdiff_t>(pfirst - f.pending_times.begin());
    if (pdrop > 0)
    {
        f.pending_times.erase(f.pending_times.begin(), pfirst);
        f.pending_values.erase(f.pending_values.begin(), f.pending_values.begin() + pdrop);
    }
}

bool Px4PlotManager::take_live_delta(size_t index, LiveDelta& out)
{
    if (index >= fields_.size() || !fields_[index].live)
        return false;
    PlotField& f = fields_[index];
    out.times.clear();
    out.values.clear();
    out.times.swap(f.pending_times);
    out.values.swap(f.pending_values);
    out.trim      = !out.times.empty();
    out.keep_from = f.pending_keep_from;
    return true;
}

void Px4PlotManager::discard_live_delta(size_t index)
{
    if (index >= fields_.size())
        return;
    fields_[index].pending_times.clear();
    fields_[index].pending_values.clear();
}

bool Px4PlotManager::live_x_extent(double& lo, double& hi) const
{
    bool any = false;
    for (const auto& f : fields_)
    {
        if (!f.live || f.times.empty())
            continue;
        lo  = any ? std::min(lo, f.times.front()) : f.times.front();
        hi  = any ? std::max(hi, f.times.back()) : f.times.back();
        any = true;
    }
    return any;
}

std::string px4_default_field_label(const std::string& topic,
                                    const std::string& field_path,
                                    uint8_t            multi_id)
{
    return (multi_id == 0 ? topic : topic + "[" + std::to_string(multi_id) + "]") + "."
           + field_path;
}

uint8_t px4_choose_instance(const std::string& topic, std::span<const Px4TopicInstance> instances)
{
    if (instances.empty())
        return 0;
    // Most messages wins, the lowest id on a tie.
    auto better = [](const Px4TopicInstance& a, const Px4TopicInstance& b)
    { return a.messages > b.messages || (a.messages == b.messages && a.multi_id < b.multi_id); };

    const Px4TopicInstance* best = nullptr;
    if (topic == "battery_status")
    {
        for (const auto& in : instances)
            if (in.connected_fraction > 0.5 && in.messages > 0 && (!best || better(in, *best)))
                best = &in;
    }
    if (!best)
        for (const auto& in : instances)
            if (!best || better(in, *best))
                best = &in;
    return best->multi_id;
}

// ---------------------------------------------------------------------------
// add_field
// ---------------------------------------------------------------------------

size_t Px4PlotManager::add_field(const std::string& topic,
                                 const std::string& field,
                                 int                array_idx,
                                 uint8_t            multi_id)
{
    for (size_t i = 0; i < fields_.size(); ++i)
    {
        const auto& e = fields_[i];
        if (e.topic == topic && e.field == field && e.array_idx == array_idx
            && e.multi_id == multi_id)
            return i;
    }

    PlotField pf;
    pf.topic     = topic;
    pf.field     = field;
    pf.array_idx = array_idx;
    pf.multi_id  = multi_id;

    // Generate label.
    pf.label = px4_default_field_label(topic, field_path(field, array_idx), multi_id);

    // Fill data if ULog is loaded.
    if (ulog_)
        refresh_ulog_field(pf);

    fields_.push_back(std::move(pf));
    bump_revision();
    return fields_.size() - 1;
}

// ---------------------------------------------------------------------------
// add_live_field
// ---------------------------------------------------------------------------

size_t Px4PlotManager::add_live_field(const std::string& channel, const std::string& field)
{
    for (size_t i = 0; i < fields_.size(); ++i)
        if (fields_[i].live && fields_[i].topic == channel && fields_[i].field == field)
            return i;

    PlotField pf;
    pf.topic = channel;
    pf.field = field;
    pf.label = channel + "." + field;
    pf.live  = true;

    fields_.push_back(std::move(pf));
    bump_revision();
    return fields_.size() - 1;
}

// ---------------------------------------------------------------------------
// remove_field
// ---------------------------------------------------------------------------

void Px4PlotManager::remove_field(size_t index)
{
    if (index < fields_.size())
    {
        fields_.erase(fields_.begin() + static_cast<ptrdiff_t>(index));
        bump_revision();
    }
}

// ---------------------------------------------------------------------------
// remove_topic
// ---------------------------------------------------------------------------

void Px4PlotManager::remove_topic(const std::string& topic)
{
    const size_t old_size = fields_.size();
    fields_.erase(std::remove_if(fields_.begin(),
                                 fields_.end(),
                                 [&](const PlotField& f) { return f.topic == topic; }),
                  fields_.end());
    if (fields_.size() != old_size)
        bump_revision();
}

// ---------------------------------------------------------------------------
// available_topics
// ---------------------------------------------------------------------------

std::vector<std::string> Px4PlotManager::available_topics() const
{
    std::vector<std::string> result;

    if (ulog_ && ulog_->is_open())
    {
        result = ulog_->topic_names();
    }
    else if (bridge_ && bridge_->is_connected())
    {
        result = bridge_->channel_names();
    }

    std::sort(result.begin(), result.end());
    return result;
}

// ---------------------------------------------------------------------------
// topic_fields
// ---------------------------------------------------------------------------

std::pair<std::string, uint8_t> Px4PlotManager::split_topic_key(const std::string& key)
{
    const size_t open = key.rfind('[');
    if (open != std::string::npos && open > 0 && key.back() == ']')
    {
        int         id    = 0;
        const char* first = key.data() + open + 1;
        const char* last  = key.data() + key.size() - 1;
        const auto  res   = std::from_chars(first, last, id);
        if (res.ec == std::errc() && res.ptr == last && id >= 0 && id <= 255)
            return {key.substr(0, open), static_cast<uint8_t>(id)};
    }
    return {key, 0};
}

std::vector<Px4TopicInstance> Px4PlotManager::topic_instances(const std::string& topic) const
{
    std::vector<Px4TopicInstance> result;
    if (!ulog_ || !ulog_->is_open())
        return result;
    for (const auto& [key, series] : ulog_->all_data())
    {
        if (series.message_name != topic)
            continue;
        Px4TopicInstance in;
        in.multi_id = series.multi_id;
        in.messages = series.rows.size();
        if (topic == "battery_status" && index_ && in.messages > 0)
        {
            logs::LogSeries connected;
            const auto      idx = index_->find_field(ulog_key(topic, series.multi_id), "connected");
            if (idx && index_->read(*idx, connected) && !connected.values.empty())
            {
                size_t on = 0;
                for (float v : connected.values)
                    on += v != 0.0f ? 1 : 0;
                in.connected_fraction =
                    static_cast<double>(on) / static_cast<double>(connected.values.size());
            }
        }
        result.push_back(in);
    }
    std::sort(result.begin(),
              result.end(),
              [](const Px4TopicInstance& a, const Px4TopicInstance& b)
              { return a.multi_id < b.multi_id; });
    return result;
}

uint8_t Px4PlotManager::best_instance(const std::string& topic) const
{
    const auto instances = topic_instances(topic);
    return px4_choose_instance(topic, instances);
}

std::vector<std::string> Px4PlotManager::topic_fields(const std::string& topic,
                                                      uint8_t            multi_id) const
{
    std::vector<std::string> result;

    if (ulog_ && ulog_->is_open() && index_)
    {
        const std::string key = ulog_key(topic, multi_id);
        for (const auto& f : index_->fields())
        {
            if (f.topic == key)
                result.push_back(f.path);
        }
        // Derived signals the log can supply (a real field of the same name wins).
        if (!result.empty())
            for (auto& name : available_derived_signals(
                     topic,
                     multi_id,
                     [this](const std::string& t, uint8_t m, const std::string& p)
                     { return has_ulog_field(t, m, p); }))
                if (std::find(result.begin(), result.end(), name) == result.end())
                    result.push_back(std::move(name));
    }
    else if (bridge_ && bridge_->is_connected())
    {
        auto latest = bridge_->channel_latest(topic);
        if (latest)
        {
            for (auto& tf : latest->fields)
                result.emplace_back(tf.name);
        }
    }

    return result;
}

// ---------------------------------------------------------------------------
// refresh_ulog_field
// ---------------------------------------------------------------------------

void Px4PlotManager::refresh_ulog_field(PlotField& f)
{
    std::vector<double> times;
    std::vector<float>  values;
    if (extract_ulog_field(f.topic, f.field, f.array_idx, f.multi_id, times, values))
    {
        f.times  = std::move(times);
        f.values = std::move(values);
    }
}

bool Px4PlotManager::extract_ulog_field(const std::string&   topic,
                                        const std::string&   field,
                                        int                  array_idx,
                                        uint8_t              multi_id,
                                        std::vector<double>& times,
                                        std::vector<float>&  values) const
{
    if (!ulog_ || !ulog_->is_open() || !index_)
        return false;

    // A user formula: the field is the expression text.
    if (topic == kFormulaTopic)
    {
        std::string error;
        return evaluate_formula_text(field, times, values, error);
    }

    const auto idx = index_->find_field(ulog_key(topic, multi_id), field_path(field, array_idx));
    if (!idx)
    {
        // Not logged: a derived signal of this topic, computed from logged fields.
        const DerivedSignalDef* def = find_derived_signal(topic, field_path(field, array_idx));
        if (!def)
            return false;
        return compute_derived_signal(
            *def,
            multi_id,
            [this](const std::string&   t,
                   uint8_t              m,
                   const std::string&   p,
                   std::vector<double>& ts,
                   std::vector<float>&  vs) { return extract_ulog_field(t, p, -1, m, ts, vs); },
            times,
            values);
    }

    logs::LogSeries series;
    if (!index_->read(*idx, series))
        return false;
    times  = std::move(series.time);
    values = std::move(series.values);
    return true;
}

bool Px4PlotManager::has_ulog_field(const std::string& topic,
                                    uint8_t            multi_id,
                                    const std::string& path) const
{
    if (!ulog_ || !ulog_->is_open() || !index_)
        return false;

    if (topic == kFormulaTopic)
    {
        ParsedFormula formula;
        std::string   error;
        if (!parse_formula(path, formula, error))
            return false;
        return std::all_of(formula.operands.begin(),
                           formula.operands.end(),
                           [this](const FormulaOperand& op)
                           {
                               const uint8_t multi = op.multi_id >= 0
                                                         ? static_cast<uint8_t>(op.multi_id)
                                                         : best_instance(op.topic);
                               return has_ulog_field(op.topic, multi, op.path);
                           });
    }

    if (index_->find_field(ulog_key(topic, multi_id), path))
        return true;
    const DerivedSignalDef* def = find_derived_signal(topic, path);
    if (!def)
        return false;
    const auto inputs = derived_inputs(*def, multi_id);
    return std::all_of(
        inputs.begin(),
        inputs.end(),
        [this](const DerivedInput& in)
        { return index_->find_field(ulog_key(in.topic, in.multi_id), in.path).has_value(); });
}

bool Px4PlotManager::evaluate_formula_text(const std::string&   text,
                                           std::vector<double>& times,
                                           std::vector<float>&  values,
                                           std::string&         error) const
{
    times.clear();
    values.clear();
    if (!ulog_ || !ulog_->is_open() || !index_)
    {
        error = "Open a ULog first";
        return false;
    }
    ParsedFormula formula;
    if (!parse_formula(text, formula, error))
        return false;
    return evaluate_formula(
        formula,
        [this](const std::string&   t,
               uint8_t              m,
               const std::string&   p,
               std::vector<double>& ts,
               std::vector<float>&  vs) { return extract_ulog_field(t, p, -1, m, ts, vs); },
        [this](const std::string& topic) { return best_instance(topic); },
        times,
        values,
        error);
}

}   // namespace spectra::adapters::px4
