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
    last_seen_ts_.clear();
    bump_revision();
}

// ---------------------------------------------------------------------------
// poll (real-time mode)
// ---------------------------------------------------------------------------

void Px4PlotManager::poll()
{
    if (!bridge_ || !bridge_->is_receiving())
        return;

    bool changed = false;
    for (auto& f : fields_)
        changed |= refresh_live_field(f);

    if (changed)
        bump_revision();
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
    pf.label = topic + "." + field_path(field, array_idx);
    if (multi_id > 0)
        pf.label += " (" + std::to_string(multi_id) + ")";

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
    PlotField pf;
    pf.topic = channel;
    pf.field = field;
    pf.label = channel + "." + field;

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
    else if (bridge_ && bridge_->is_receiving())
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
    }
    else if (bridge_ && bridge_->is_receiving())
    {
        auto latest = bridge_->channel_latest(topic);
        if (latest)
        {
            for (auto& tf : latest->fields)
                result.push_back(tf.name);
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

    const auto idx = index_->find_field(ulog_key(topic, multi_id), field_path(field, array_idx));
    if (!idx)
        return false;

    logs::LogSeries series;
    if (!index_->read(*idx, series))
        return false;
    times  = std::move(series.time);
    values = std::move(series.values);
    return true;
}

// ---------------------------------------------------------------------------
// refresh_live_field
// ---------------------------------------------------------------------------

bool Px4PlotManager::refresh_live_field(PlotField& f)
{
    if (!bridge_)
        return false;

    auto msgs = bridge_->channel_snapshot(f.topic);
    if (msgs.empty())
        return false;

    // Rebuild time series from channel buffer.
    f.times.clear();
    f.values.clear();
    f.times.reserve(msgs.size());
    f.values.reserve(msgs.size());

    // Reference time: first message timestamp.
    uint64_t t0 = msgs.front().timestamp_us;

    for (auto& msg : msgs)
    {
        const double t = static_cast<double>(msg.timestamp_us - t0) * 1e-6;

        // Trim to time window.
        const double t_end = static_cast<double>(msgs.back().timestamp_us - t0) * 1e-6;
        if (t < t_end - time_window_s_)
            continue;

        // Find the matching field.
        for (auto& tf : msg.fields)
        {
            if (tf.name == f.field)
            {
                f.times.push_back(t);
                f.values.push_back(static_cast<float>(tf.value));
                break;
            }
        }
    }

    return true;
}

}   // namespace spectra::adapters::px4
