#include "ui/topic_list_panel.hpp"
#include "ui/field_drag_drop.hpp"
#include "ui/topic_echo_panel.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <iterator>
#include <optional>

#include "field_path.hpp"
#include "large_message_types.hpp"
#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme_imgui.hpp"

    #include "ui/field_colors.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/shell/shell_style.hpp"
    #include "ui/theme/icons.hpp"
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static int64_t wall_clock_ns()
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
}

static std::string lowercase_copy(std::string text)
{
    std::transform(text.begin(),
                   text.end(),
                   text.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return text;
}

#ifdef SPECTRA_USE_IMGUI
// A copy of `field` and its children with the path prefix `from` replaced by
// `to`: the fields of one element of an array of messages.
static FieldDescriptor with_path_prefix(const FieldDescriptor& field,
                                        const std::string&     from,
                                        const std::string&     to)
{
    FieldDescriptor copy = field;
    if (copy.full_path.compare(0, from.size(), from) == 0)
        copy.full_path = to + copy.full_path.substr(from.size());
    for (auto& child : copy.children)
        child = with_path_prefix(child, from, to);
    return copy;
}

static std::string fit_text(std::string text, float max_width)
{
    if (ImGui::CalcTextSize(text.c_str()).x <= max_width)
        return text;
    while (text.size() > 4 && ImGui::CalcTextSize((text + "...").c_str()).x > max_width)
        text.pop_back();
    return text + "...";
}

static float chip_button_width(const char* label)
{
    return ImGui::CalcTextSize(label ? label : "").x + spectra::ui::tokens::CHIP_PADDING_H * 2.0f;
}

static void draw_wrapped_filter_chips(
    const TopicListPanel::TopicCategoryFilter*                      filters,
    const char* const*                                              labels,
    size_t                                                          count,
    TopicListPanel::TopicCategoryFilter                             active,
    const std::function<void(TopicListPanel::TopicCategoryFilter)>& on_select)
{
    constexpr float kSpacing      = 6.0f;
    const float     content_right = ImGui::GetWindowContentRegionMax().x;
    const float     content_left  = ImGui::GetWindowContentRegionMin().x;

    auto draw_chip = [&](size_t index)
    {
        if (spectra::ui::widgets::filter_chip(labels[index], active == filters[index]))
            on_select(filters[index]);
    };

    for (size_t i = 0; i < count;)
    {
        float row_x        = content_left;
        bool  first_in_row = true;
        while (i < count)
        {
            const float chip_w = chip_button_width(labels[i]);
            const float needed = first_in_row ? chip_w : (kSpacing + chip_w);
            if (!first_in_row && row_x + needed > content_right - 2.0f)
                break;
            if (!first_in_row)
                ImGui::SameLine(0.0f, kSpacing);
            draw_chip(i);
            row_x += needed;
            first_in_row = false;
            ++i;
        }
    }
}
#endif

// ---------------------------------------------------------------------------
// TopicStats
// ---------------------------------------------------------------------------

void TopicStats::push(int64_t now_ns, size_t bytes, int64_t window_ns)
{
    timestamps.push_back(now_ns);
    sizes.push_back(bytes);
    last_size        = bytes;
    last_interval_ns = last_msg_ns > 0 && !gap ? now_ns - last_msg_ns : 0;
    gap              = false;
    last_msg_ns      = now_ns;
    ++total_messages;
    total_bytes += bytes;

    const int64_t cutoff = now_ns - window_ns;
    while (!timestamps.empty() && timestamps.front() < cutoff)
    {
        timestamps.pop_front();
        sizes.pop_front();
    }
}

void TopicStats::prune_and_compute(int64_t now_ns, int64_t window_ns)
{
    const int64_t cutoff = now_ns - window_ns;

    // Remove entries older than the window.
    while (!timestamps.empty() && timestamps.front() < cutoff)
    {
        timestamps.pop_front();
        sizes.pop_front();
    }

    const size_t  n       = timestamps.size();
    const int64_t waited  = now_ns - last_msg_ns;   // for the next message
    const bool    is_slow = n < 2 && last_interval_ns >= window_ns / 2;
    if (n < 2)
    {
        // Slower than the window: the time between the last two messages, or since the last
        // one once that is longer.  Zero after three messages that did not come.
        hz            = is_slow && waited <= 3 * last_interval_ns
                            ? 1e9 / static_cast<double>(std::max(last_interval_ns, waited))
                            : 0.0;
        bandwidth_bps = hz * static_cast<double>(last_size);
    }
    else
    {
        const double span_s = static_cast<double>(timestamps.back() - timestamps.front()) * 1e-9;
        hz                  = (span_s > 0.0) ? static_cast<double>(n - 1) / span_s : 0.0;

        // BW = total bytes in window / window size in seconds.
        size_t total = 0;
        for (auto s : sizes)
            total += s;
        const double win_s = static_cast<double>(window_ns) * 1e-9;
        bandwidth_bps      = static_cast<double>(total) / win_s;
    }

    // Smoothing of the displayed rate by the time that passed, so it does not depend on how
    // often this runs.  It settles in about a second.
    constexpr double SMOOTHING_S = 0.36;
    const double     elapsed_s =
        last_compute_ns > 0 ? static_cast<double>(now_ns - last_compute_ns) * 1e-9 : 0.0;
    last_compute_ns = now_ns;
    if (is_slow || displayed_hz <= 0.0)
        displayed_hz = hz;   // steady already, or the first value
    else
        displayed_hz = hz + (displayed_hz - hz) * std::exp(-std::max(0.0, elapsed_s) / SMOOTHING_S);
    if (hz <= 0.0 && displayed_hz < 0.05)
        displayed_hz = 0.0;

    // A slow topic gets three times its period, so the dot does not flicker.
    active = last_msg_ns > 0 && waited < std::max<int64_t>(2'000'000'000LL, 3 * last_interval_ns);

    // Sample Hz history once per second for sparkline.
    const int64_t sample_interval_ns = 1'000'000'000LL;
    if (last_hz_sample_ns == 0 || (now_ns - last_hz_sample_ns) >= sample_interval_ns)
    {
        hz_history.push_back(static_cast<float>(hz));
        if (hz_history.size() > HZ_HISTORY_LEN)
            hz_history.pop_front();
        last_hz_sample_ns = now_ns;
    }
}

// ---------------------------------------------------------------------------
// TopicListPanel — construction
// ---------------------------------------------------------------------------

TopicListPanel::TopicListPanel()
{
    std::memset(filter_buf_, 0, sizeof(filter_buf_));
}

TopicListPanel::~TopicListPanel() = default;

void TopicListPanel::set_column_visibility(const ColumnVisibility& visibility)
{
    col_show_type_ = visibility.show_type;
    col_show_hz_   = visibility.show_hz;
    col_show_pubs_ = visibility.show_pubs;
    col_show_subs_ = visibility.show_subs;
    col_show_bw_   = visibility.show_bw;
    col_show_age_  = visibility.show_age;
}

TopicListPanel::ColumnVisibility TopicListPanel::column_visibility() const
{
    return {
        .show_type = col_show_type_,
        .show_hz   = col_show_hz_,
        .show_pubs = col_show_pubs_,
        .show_subs = col_show_subs_,
        .show_bw   = col_show_bw_,
        .show_age  = col_show_age_,
    };
}

void TopicListPanel::set_filter_changed()
{
    rows_dirty_    = true;
    scroll_to_top_ = true;
}

// ---------------------------------------------------------------------------
// Wiring
// ---------------------------------------------------------------------------

void TopicListPanel::set_topic_discovery(TopicDiscovery* disc)
{
    disc_            = disc;
    seen_generation_ = UINT64_MAX;   // force a copy on the next draw
}

// ---------------------------------------------------------------------------
// Statistics injection (executor thread)
// ---------------------------------------------------------------------------

void TopicListPanel::notify_message(const std::string& topic_name, size_t bytes)
{
    const int64_t               now = wall_clock_ns();
    std::lock_guard<std::mutex> lk(stats_mutex_);
    stats_map_[topic_name].push(now, bytes, static_cast<int64_t>(stats_window_ms_) * 1'000'000LL);
}

// ---------------------------------------------------------------------------
// Testing helpers
// ---------------------------------------------------------------------------

namespace
{

std::vector<TopicInfo> merge_bag_topics(const std::vector<TopicInfo>& live,
                                        const std::vector<TopicInfo>& bag)
{
    std::vector<TopicInfo>          out = live;
    std::unordered_set<std::string> names;
    for (const TopicInfo& info : live)
        names.insert(info.name);
    for (const TopicInfo& info : bag)
    {
        if (!names.contains(info.name))
            out.push_back(info);
    }
    return out;
}

}   // namespace

void TopicListPanel::set_topics(const std::vector<TopicInfo>& topics)
{
    std::lock_guard<std::mutex> lk(topics_mutex_);
    live_topics_ = topics;
    topics_      = merge_bag_topics(live_topics_, bag_topics_);
    index_topics();
    rebuild_tree();
}

void TopicListPanel::update_live_topics(std::vector<TopicInfo> fresh)
{
    std::lock_guard<std::mutex> lk_t(topics_mutex_);
    live_topics_ = std::move(fresh);
    fresh        = merge_bag_topics(live_topics_, bag_topics_);

    // The tree holds names only; counts and types may change without it.
    const bool same_names =
        std::equal(topics_.begin(),
                   topics_.end(),
                   fresh.begin(),
                   fresh.end(),
                   [](const TopicInfo& a, const TopicInfo& b) { return a.name == b.name; });
    topics_ = std::move(fresh);
    index_topics();
    if (!same_names)
        rebuild_tree();

    // Drop rolling stats for topics that disappeared from discovery.
    std::lock_guard<std::mutex> lk(stats_mutex_);
    std::erase_if(stats_map_,
                  [&](const auto& entry) { return !topic_index_.contains(entry.first); });
}

std::vector<TopicInfo> TopicListPanel::topics() const
{
    std::lock_guard<std::mutex> lk(topics_mutex_);
    return topics_;
}

void TopicListPanel::set_bag_topics(const std::vector<TopicInfo>&           topics,
                                    std::unordered_map<std::string, double> hz)
{
    std::lock_guard<std::mutex> lk(topics_mutex_);
    bag_topics_ = topics;
    bag_hz_     = std::move(hz);
    for (TopicInfo& info : bag_topics_)
        info.details_known = true;   // nobody publishes them
    topics_ = merge_bag_topics(live_topics_, bag_topics_);
    index_topics();
    rebuild_tree();
}

void TopicListPanel::set_filter(const std::string& f)
{
    filter_str_           = f;
    filter_key_           = lowercase_copy(f);
    const size_t copy_len = std::min(f.size(), sizeof(filter_buf_) - 1);
    std::memcpy(filter_buf_, f.c_str(), copy_len);
    filter_buf_[copy_len] = '\0';
    set_filter_changed();
}

void TopicListPanel::set_category_filter(TopicCategoryFilter filter)
{
    if (category_filter_ == filter)
        return;
    category_filter_ = filter;
    set_filter_changed();
}

TopicListPanel::StatsSnapshot TopicListPanel::stats_for(const std::string& topic_name) const
{
    const int64_t               now = wall_clock_ns();
    std::lock_guard<std::mutex> lk(stats_mutex_);
    auto                        it = stats_map_.find(topic_name);
    if (it == stats_map_.end())
    {
        return {0.0, 0.0, false, 0};
    }
    // Compute on a copy so we don't mutate under const.
    TopicStats copy = it->second;
    copy.prune_and_compute(now, static_cast<int64_t>(stats_window_ms_) * 1'000'000LL);
    return {copy.hz, copy.bandwidth_bps, copy.active, copy.total_messages};
}

size_t TopicListPanel::topic_count() const
{
    std::lock_guard<std::mutex> lk(topics_mutex_);
    return topics_.size();
}

size_t TopicListPanel::filtered_topic_count() const
{
    std::lock_guard<std::mutex> lk(topics_mutex_);
    size_t                      count = 0;
    for (size_t i = 0; i < topics_.size(); ++i)
        count += passes_topic_filter(i) ? 1 : 0;
    return count;
}

// ---------------------------------------------------------------------------
// Tree building
// ---------------------------------------------------------------------------

/*static*/ std::pair<std::string, std::string> TopicListPanel::split_namespace(
    const std::string& topic_name)
{
    // Find last '/' to split leaf from namespace.
    const auto pos = topic_name.rfind('/');
    if (pos == std::string::npos || pos == 0)
    {
        // No namespace or root-level topic.
        return {"/", topic_name.substr(pos == std::string::npos ? 0 : 1)};
    }
    return {topic_name.substr(0, pos), topic_name.substr(pos + 1)};
}

void TopicListPanel::index_topics()
{
    // Assumes topics_mutex_ is held by caller.
    const size_t count = topics_.size();
    search_keys_.assign(count, {});
    topic_index_.clear();
    topic_index_.reserve(count);
    by_name_.resize(count);
    for (size_t i = 0; i < count; ++i)
    {
        const TopicInfo& info = topics_[i];
        SearchKey&       key  = search_keys_[i];
        key.name              = lowercase_copy(info.name);
        for (const std::string& type : info.types)
            key.types += lowercase_copy(type) + '\n';
        if (!info.types.empty())
            key.type = lowercase_copy(info.types.front());
        topic_index_.emplace(info.name, i);
        by_name_[i] = i;
    }
    std::ranges::sort(by_name_,
                      {},
                      [this](size_t i) -> const std::string& { return topics_[i].name; });
    update_rates(/*compute=*/false);
}

void TopicListPanel::update_rates(bool compute)
{
    const int64_t now    = wall_clock_ns();
    const int64_t window = static_cast<int64_t>(stats_window_ms_) * 1'000'000LL;
    if (compute)
        last_rates_ns_ = now;

    row_stats_.assign(topics_.size(), {});
    measured_count_ = 0;
    active_count_   = 0;
    for (size_t i = 0; i < topics_.size(); ++i)
    {
        const bool measured = rate_state(topics_[i]) == TopicRateState::Measured;
        RowStats&  row      = row_stats_[i];
        if (const auto recorded = bag_hz_.find(topics_[i].name); recorded != bag_hz_.end())
        {
            row.displayed_hz = recorded->second;
            row.active       = recorded->second > 0.0;
        }
        else
        {
            // Per topic: the thread that receives the messages waits for this.
            std::lock_guard<std::mutex> lk(stats_mutex_);
            const auto                  it = stats_map_.find(topics_[i].name);
            if (it != stats_map_.end())
            {
                TopicStats& stats = it->second;
                if (compute)
                    stats.prune_and_compute(now, window);
                // A history with gaps would draw them as zeros, and the time to the next
                // message would be no period.
                if (!measured)
                {
                    stats.hz_history.clear();
                    stats.last_interval_ns = 0;
                    stats.gap              = true;
                }
                row.displayed_hz  = stats.displayed_hz;
                row.bandwidth_bps = stats.bandwidth_bps;
                row.active        = stats.active;
                row.hz_history    = stats.hz_history;
                if (stats.last_msg_ns > 0)
                    row.age_ns = std::max<int64_t>(0, now - stats.last_msg_ns);
            }
        }
        measured_count_ += measured ? 1 : 0;
        active_count_ += measured && row.active ? 1 : 0;
    }
    rows_dirty_ = true;
}

TopicListPanel::NamespaceNode& TopicListPanel::namespace_node(const std::string& ns)
{
    const auto it = ns_tree_.find(ns);
    if (it != ns_tree_.end())
        return it->second;

    NamespaceNode& node  = ns_tree_[ns];
    const auto     slash = ns.rfind('/');
    node.ns              = ns;
    node.label           = slash == std::string::npos ? ns : ns.substr(slash + 1);
    if (slash == std::string::npos || slash == 0)
        root_namespaces_.push_back(ns);
    else
        namespace_node(ns.substr(0, slash)).children.push_back(ns);
    return node;
}

void TopicListPanel::rebuild_tree()
{
    // Assumes topics_mutex_ is held by caller.
    ns_tree_.clear();
    root_namespaces_.clear();
    root_topics_.clear();
    rows_dirty_ = true;

    for (const size_t i : by_name_)
    {
        const std::string ns = split_namespace(topics_[i].name).first;
        if (ns == "/")
            root_topics_.push_back(i);
        else
            namespace_node(ns).topics.push_back(i);
    }

    std::ranges::sort(root_namespaces_);
    for (auto& [ns, node] : ns_tree_)
        std::ranges::sort(node.children);
}

// ---------------------------------------------------------------------------
// Rows that pass the filter
// ---------------------------------------------------------------------------

bool TopicListPanel::matches_text_filter(size_t index) const
{
    const SearchKey& key = search_keys_[index];
    return filter_key_.empty() || key.name.find(filter_key_) != std::string::npos
           || key.types.find(filter_key_) != std::string::npos;
}

bool TopicListPanel::passes_topic_filter(size_t index) const
{
    if (!matches_text_filter(index))
        return false;

    const std::string& type  = search_keys_[index].type;
    const std::string& name  = search_keys_[index].name;
    const RowStats&    stats = row_stats_[index];
    auto               has   = [](const std::string& haystack, const char* needle)
    { return haystack.find(needle) != std::string::npos; };

    switch (category_filter_)
    {
        case TopicCategoryFilter::All:
            return true;
        case TopicCategoryFilter::Numeric:
            return has(type, "std_msgs/msg/float") || has(type, "std_msgs/msg/int")
                   || has(type, "std_msgs/msg/u") || has(type, "geometry_msgs/msg/twist")
                   || has(type, "geometry_msgs/msg/vector3") || has(type, "sensor_msgs/msg/imu")
                   || has(type, "sensor_msgs/msg/jointstate") || has(type, "nav_msgs/msg/odometry");
        case TopicCategoryFilter::Images:
            return has(type, "image") || has(type, "camera") || has(name, "image");
        case TopicCategoryFilter::Tf:
            return name == "/tf" || name == "/tf_static" || has(type, "tf2_msgs/");
        case TopicCategoryFilter::Diagnostics:
            return has(type, "diagnostic_msgs/") || has(name, "diagnostic");
        case TopicCategoryFilter::Active:
            return stats.active;
        case TopicCategoryFilter::HighHz:
            return stats.displayed_hz >= 10.0;
    }
    return true;
}

bool TopicListPanel::is_favorite(const std::string& topic_name) const
{
    return is_favorite_cb_ ? is_favorite_cb_(topic_name) : false;
}

void TopicListPanel::update_rows()
{
    if (!rows_dirty_)
        return;
    rows_dirty_ = false;

    favorite_rows_.clear();
    flat_rows_.clear();
    root_rows_.clear();
    // Favorites are listed above the tree, not in it.
    std::vector<char> listed(topics_.size(), 0);
    for (const size_t i : by_name_)
    {
        if (!passes_topic_filter(i))
            continue;
        const bool favorite = is_favorite(topics_[i].name);
        listed[i]           = favorite ? 0 : 1;
        (favorite ? favorite_rows_ : flat_rows_).push_back(i);
    }
    std::ranges::copy_if(root_topics_,
                         std::back_inserter(root_rows_),
                         [&](size_t i) { return listed[i] != 0; });
    for (const auto& ns : root_namespaces_)
        update_subtree_rows(ns_tree_[ns], listed);
}

bool TopicListPanel::update_subtree_rows(NamespaceNode& node, const std::vector<char>& listed)
{
    node.rows.clear();
    std::ranges::copy_if(node.topics,
                         std::back_inserter(node.rows),
                         [&](size_t i) { return listed[i] != 0; });
    node.visible_in_subtree = !node.rows.empty();
    // Visit every child, even once visible, so each node is refreshed.
    for (const auto& child : node.children)
    {
        if (update_subtree_rows(ns_tree_[child], listed))
            node.visible_in_subtree = true;
    }
    return node.visible_in_subtree;
}

std::vector<std::string> TopicListPanel::visible_tree_entries()
{
    std::lock_guard<std::mutex> lk_t(topics_mutex_);
    rows_dirty_ = true;
    update_rows();

    std::vector<std::string> out;
    for (const size_t i : root_rows_)
        out.push_back(topics_[i].name);
    for (const auto& ns : root_namespaces_)
        append_visible_entries(ns, out);
    return out;
}

void TopicListPanel::append_visible_entries(const std::string&        ns,
                                            std::vector<std::string>& out) const
{
    const auto it = ns_tree_.find(ns);
    if (it == ns_tree_.end() || !it->second.visible_in_subtree)
        return;

    out.push_back(ns);
    for (const size_t i : it->second.rows)
        out.push_back(topics_[i].name);
    for (const auto& child : it->second.children)
        append_visible_entries(child, out);
}

// ---------------------------------------------------------------------------
// Formatting helpers
// ---------------------------------------------------------------------------

/*static*/ std::string TopicListPanel::format_hz(double hz)
{
    if (hz <= 0.0)
        return "-";
    if (hz >= 1000.0)
        return std::format("{:.0f}", hz);
    return std::format("{:.2f}", hz);
}

/*static*/ std::string TopicListPanel::rate_text(TopicRateState state, double hz)
{
    if (state != TopicRateState::Measured)
        return "-";
    return hz > 0.0 ? format_hz(hz) : "0";
}

/*static*/ std::string TopicListPanel::endpoint_text(const TopicInfo& info, int total, int local)
{
    return info.details_known ? std::to_string(std::max(0, total - local)) : "...";
}

/*static*/ std::string TopicListPanel::type_conflict_text(const TopicInfo& info)
{
    if (info.types.size() < 2)
        return {};
    std::string out = "Published with several types; the first one is read:";
    for (const std::string& type : info.types)
        out += "\n" + type;
    return out;
}

/*static*/ std::string TopicListPanel::count_text(size_t listed, size_t all)
{
    if (listed < all)
        return std::format("{} of {} topics", listed, all);
    return std::format("{} topic{}", all, all == 1 ? "" : "s");
}

/*static*/ std::string TopicListPanel::no_nodes_text(std::optional<size_t> domain)
{
    return std::format("No other ROS nodes{}. Start your nodes, or check that ROS_DOMAIN_ID and "
                       "the network settings are the same as theirs.",
                       domain ? std::format(" on domain {}", *domain) : std::string());
}

std::optional<size_t> TopicListPanel::domain_id() const
{
    return disc_ ? std::optional(disc_->domain_id()) : std::nullopt;
}

bool TopicListPanel::only_own_topics() const
{
    return bag_topics_.empty() && !live_topics_.empty()
           && std::ranges::all_of(live_topics_,
                                  [](const TopicInfo& t)
                                  {
                                      return t.details_known
                                             && t.publisher_count <= t.local_publisher_count
                                             && t.subscriber_count <= t.local_subscriber_count;
                                  });
}

/*static*/ const char* TopicListPanel::rate_state_reason(TopicRateState state)
{
    switch (state)
    {
        case TopicRateState::Measured:
            break;
        case TopicRateState::NotMeasured:
            return "Not measured: the app does not subscribe to this topic.";
        case TopicRateState::LargeType:
            return "Not measured: images, point clouds and maps are subscribed only on request.";
        case TopicRateState::LimitReached:
            return "Not measured: too many topics are measured already. Filter the list to see "
                   "this one.";
    }
    return "";
}

TopicRateState TopicListPanel::rate_state(const TopicInfo& info) const
{
    return rate_state_cb_ ? rate_state_cb_(info) : TopicRateState::Measured;
}

/*static*/ std::string TopicListPanel::format_bw(double bps)
{
    if (bps <= 0.0)
        return "-";
    if (bps >= 1024.0 * 1024.0)
        return std::format("{:.1f} MB/s", bps / (1024.0 * 1024.0));
    if (bps >= 1024.0)
        return std::format("{:.1f} KB/s", bps / 1024.0);
    return std::format("{:.0f} B/s", bps);
}

/*static*/ std::string TopicListPanel::format_age(int64_t age_ns)
{
    if (age_ns < 0)
        return "-";
    const double age_s = static_cast<double>(age_ns) * 1e-9;
    if (age_s < 1.0)
        return std::format("{:.0f} ms", age_s * 1000.0);
    if (age_s < 60.0)
        return std::format("{:.1f} s", age_s);
    if (age_s < 3600.0)
        return std::format("{:.0f} min", age_s / 60.0);
    return std::format("{:.1f} h", age_s / 3600.0);
}

/*static*/ int64_t TopicListPanel::now_ns()
{
    return wall_clock_ns();
}

// ---------------------------------------------------------------------------
// ImGui rendering
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Field tree schema (no ImGui dependency)
// ---------------------------------------------------------------------------

static void collect_leaf_paths(const std::vector<FieldDescriptor>& fields,
                               std::vector<std::string>&           out)
{
    for (const auto& field : fields)
    {
        // An array is one row: the plotting path takes no indexed paths.
        if (field.is_array || field.children.empty())
            out.push_back(field.full_path);
        else
            collect_leaf_paths(field.children, out);
    }
}

const MessageSchema* TopicListPanel::schema_for_type(const std::string& type_name)
{
    auto it = type_schemas_.find(type_name);
    if (it == type_schemas_.end())
        it = type_schemas_.emplace(type_name, introspector_.introspect(type_name)).first;
    return it->second.get();
}

std::string TopicListPanel::topic_type(const std::string& topic_name) const
{
    std::lock_guard<std::mutex> lk(topics_mutex_);
    const auto                  it = topic_index_.find(topic_name);
    if (it == topic_index_.end() || topics_[it->second].types.empty())
        return {};
    return topics_[it->second].types.front();
}

std::string TopicListPanel::schema_error_text(const std::string& type_name)
{
    if (type_name.empty())
        return "Cannot list fields: the topic has no message type";
    return std::format("Cannot introspect message type '{}'", type_name);
}

std::vector<std::string> TopicListPanel::field_leaves(const std::string& topic_name)
{
    std::vector<std::string> leaves;
    const std::string        type_name = topic_type(topic_name);
    if (type_name.empty())
        return leaves;
    if (const MessageSchema* schema = schema_for_type(type_name))
        collect_leaf_paths(schema->fields, leaves);
    return leaves;
}

std::string TopicListPanel::field_tree_error(const std::string& topic_name)
{
    const std::string type_name = topic_type(topic_name);
    if (!type_name.empty() && schema_for_type(type_name))
        return {};
    return schema_error_text(type_name);
}

// ---------------------------------------------------------------------------
// Values of expanded topics
// ---------------------------------------------------------------------------

void TopicListPanel::set_echo_factory(EchoFactory factory)
{
    inline_echoes_.clear();
    echo_factory_ = std::move(factory);
}

TopicEchoPanel* TopicListPanel::echo_for(const std::string& topic_name,
                                         const std::string& type_name)
{
    if (echo_panel_ && echo_panel_->topic_name() == topic_name)
    {
        inline_echoes_.erase(topic_name);
        return echo_panel_;
    }
    const auto it = inline_echoes_.find(topic_name);
    if (it != inline_echoes_.end())
    {
        it->second.panel->set_topic(topic_name, type_name);
        return it->second.panel.get();
    }
    // Not for images and the like, which would only be asked for permission.
    if (!echo_factory_ || type_name.empty() || is_large_message_type(type_name))
        return nullptr;
    std::unique_ptr<TopicEchoPanel> panel = echo_factory_(topic_name);
    if (!panel)
        return nullptr;
    panel->set_max_messages(1);
    panel->set_topic(topic_name, type_name);
    return (inline_echoes_[topic_name].panel = std::move(panel)).get();
}

void TopicListPanel::release_unused_echoes(double now_s)
{
    constexpr double GRACE_S = 3.0;   // scrolling back and forth keeps the subscription
    std::erase_if(inline_echoes_,
                  [&](auto& entry)
                  {
                      InlineEcho& echo = entry.second;
                      if (echo.panel->take_shown() || echo.last_shown_s < 0.0)
                          echo.last_shown_s = now_s;
                      return now_s - echo.last_shown_s > GRACE_S;
                  });
}

#ifdef SPECTRA_USE_IMGUI

// Returns a distinguishing color for a ROS2 message type package prefix.
// e.g. "sensor_msgs/msg/Imu" → sensor category color.
static ImVec4 topic_type_color(const std::string& type_name)
{
    // Match on the package name prefix before "/msg/".
    auto              slash = type_name.find('/');
    const std::string pkg   = (slash != std::string::npos) ? type_name.substr(0, slash) : type_name;

    const auto& colors = spectra::ui::theme();
    if (pkg == "sensor_msgs")
        return spectra::ui::to_imvec4(colors.warning, 1.0f);
    if (pkg == "geometry_msgs" || pkg == "tf2_msgs")
        return spectra::ui::to_imvec4(colors.accent, 1.0f);
    if (pkg == "nav_msgs")
        return spectra::ui::to_imvec4(colors.critical, 1.0f);
    if (pkg == "std_msgs")
        return spectra::ui::to_imvec4(colors.info, 1.0f);
    if (pkg == "diagnostic_msgs")
        return spectra::ui::to_imvec4(colors.success, 1.0f);
    return spectra::ui::to_imvec4(colors.text_secondary, 1.0f);
}

// A mark behind the type of a topic whose publishers disagree about it.
static void draw_type_conflict(const TopicInfo& info)
{
    const std::string warning = TopicListPanel::type_conflict_text(info);
    if (warning.empty())
        return;
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::TextColored(field_colors::paused(), "%s", ui::icon_str(ui::Icon::Warning));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", warning.c_str());
}

void TopicListPanel::note_row_shown(const TopicInfo& info)
{
    if (ImGui::IsItemVisible() && !info.types.empty())
        shown_topics_.push_back({info.name, info.types.front()});
}

void TopicListPanel::note_rate_filter_candidates()
{
    if (category_filter_ != TopicCategoryFilter::Active
        && category_filter_ != TopicCategoryFilter::HighHz)
        return;
    // These come after the rows on screen, so they are measured as far as the limit allows.
    for (size_t i = 0; i < topics_.size(); ++i)
    {
        const TopicInfo& info = topics_[i];
        if (!info.types.empty() && matches_text_filter(i))
            shown_topics_.push_back({info.name, info.types.front()});
    }
}

void TopicListPanel::draw_measure_menu_item(const TopicInfo& info, TopicRateState state)
{
    if (!measure_cb_ || info.types.empty() || !is_large_message_type(info.types.front()))
        return;
    if (state == TopicRateState::Measured)
    {
        if (ImGui::MenuItem("Stop measuring the rate"))
            measure_cb_(info.name, false);
    }
    else if (ImGui::MenuItem("Measure the rate (receives every message)"))
    {
        measure_cb_(info.name, true);
    }
}

void TopicListPanel::report_shown_topics()
{
    if (!disc_ || last_report_ns_ == last_rates_ns_)   // as often as the rates change
        return;
    last_report_ns_ = last_rates_ns_;
    std::vector<std::string> names;
    if (!selected_topic_.empty())
        names.push_back(selected_topic_);
    for (const MonitoredTopic& topic : shown_topics_)
        names.push_back(topic.topic);
    disc_->set_shown_topics(std::move(names));
}

void TopicListPanel::draw_footer()
{
    ImGui::TextDisabled("Active: %zu / %zu measured, %zu topics",
                        active_count_,
                        measured_count_,
                        topics_.size());
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s",
                          "Only topics on screen, plotted or echoed are subscribed and measured.");
    }
}

// Draw a small inline sparkline using ImDrawList.
// Renders in the current cursor position using width × height pixels.
static void draw_hz_sparkline(const std::deque<float>& history, float width, float height)
{
    if (history.empty())
        return;

    ImVec2      p  = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    float max_val = 0.0f;
    for (float v : history)
        if (v > max_val)
            max_val = v;
    if (max_val <= 0.0f)
    {
        // No data — draw a flat baseline.
        const float y = p.y + height;
        dl->AddLine({p.x, y},
                    {p.x + width, y},
                    spectra::ui::to_imu32(spectra::ui::theme().border_default),
                    1.0f);
        ImGui::Dummy({width, height});
        return;
    }

    const float inv_max = 1.0f / max_val;
    const int   n       = static_cast<int>(history.size());
    const float step    = (n > 1) ? width / static_cast<float>(n - 1) : width;

    for (int i = 1; i < n; ++i)
    {
        const float x0 = p.x + static_cast<float>(i - 1) * step;
        const float x1 = p.x + static_cast<float>(i) * step;
        const float y0 = p.y + height * (1.0f - history[i - 1] * inv_max);
        const float y1 = p.y + height * (1.0f - history[i] * inv_max);
        dl->AddLine({x0, y0},
                    {x1, y1},
                    spectra::ui::to_imu32(spectra::ui::theme().success, 0.8f),
                    1.0f);
    }
    ImGui::Dummy({width, height});
}

void TopicListPanel::draw(bool* p_open)
{
    shown_topics_.clear();

    // Fetch discovery data OUTSIDE any lock to avoid ABBA with
    // TopicDiscovery::mutex_.
    std::vector<TopicInfo> fresh;
    bool                   have_fresh = false;
    // Copy the table only when discovery reports a change.
    if (disc_)
    {
        const uint64_t generation = disc_->generation();
        if (generation != seen_generation_)
        {
            seen_generation_ = generation;
            fresh            = disc_->topics();
            have_fresh       = true;
        }
    }

    if (have_fresh)
        update_live_topics(std::move(fresh));

    std::lock_guard<std::mutex> lk_t(topics_mutex_);

    // Four times a second: a number that changes with every frame cannot be read.
    constexpr int64_t RATES_INTERVAL_NS = 250'000'000LL;
    const int64_t     since_rates       = wall_clock_ns() - last_rates_ns_;
    if (since_rates >= RATES_INTERVAL_NS || since_rates < 0)
        update_rates(/*compute=*/true);

    // --- Window ---
    if (!ImGui::GetCurrentContext())
        return;
    // Tall enough for the search box, the filter chips and a screenful of topic rows.
    ImGui::SetNextWindowSize(ImVec2(720, 640), ImGuiCond_FirstUseEver);
    if (focus_search_)
        ImGui::SetNextWindowFocus();
    if (!spectra::ui::shell::begin_panel(title_.c_str(), p_open))
    {
        spectra::ui::shell::end_panel();
        return;
    }

    // --- Search and category filters ---
    bool filter_changed = false;
    ImGui::SetNextItemWidth(-1.0f);
    if (focus_search_)
    {
        ImGui::SetKeyboardFocusHere();
        focus_search_ = false;
    }
    if (spectra::ui::widgets::search_box(filter_buf_,
                                         sizeof(filter_buf_),
                                         "Search topics and types...",
                                         &filter_changed))
    {
        filter_str_ = filter_buf_;
        filter_key_ = lowercase_copy(filter_str_);
        set_filter_changed();
    }

    TopicCategoryFilter filter_values[] = {
        TopicCategoryFilter::All,
        TopicCategoryFilter::Numeric,
        TopicCategoryFilter::Images,
        TopicCategoryFilter::Tf,
        TopicCategoryFilter::Diagnostics,
        TopicCategoryFilter::Active,
        TopicCategoryFilter::HighHz,
    };
    const char* filter_labels[] = {
        "All",
        "Numeric",
        "Images",
        "TF",
        "Diagnostics",
        "Active",
        "High Hz",
    };
    draw_wrapped_filter_chips(filter_values,
                              filter_labels,
                              std::size(filter_labels),
                              category_filter_,
                              [this](TopicCategoryFilter filter) { set_category_filter(filter); });

    // Column visibility settings gear.
    ImGui::Spacing();
    if (spectra::ui::widgets::toolbar_button(ui::Icon::Settings, "Column visibility"))
        ImGui::OpenPopup("##col_vis");
    if (ImGui::BeginPopup("##col_vis"))
    {
        ImGui::TextDisabled("Visible columns");
        ImGui::Separator();
        ImGui::Checkbox("Type", &col_show_type_);
        ImGui::Checkbox("Hz", &col_show_hz_);
        ImGui::Checkbox("Pubs", &col_show_pubs_);
        ImGui::Checkbox("Subs", &col_show_subs_);
        ImGui::Checkbox("BW", &col_show_bw_);
        ImGui::Checkbox("Age", &col_show_age_);
        ImGui::EndPopup();
    }
    if (disc_)
    {
        ImGui::SameLine();
        if (spectra::ui::widgets::toolbar_button(ui::Icon::Refresh, "Look for topics now"))
            disc_->refresh();
    }
    update_rows();
    ImGui::SameLine();
    spectra::ui::widgets::status_pill(
        count_text(favorite_rows_.size() + flat_rows_.size(), topics_.size()).c_str(),
        spectra::ui::theme().accent,
        false);

    ImGui::Separator();

    if (topics_.empty())
    {
        // Show skeleton rows until the first discovery pass has completed.
        if (disc_ && !disc_->first_refresh_done())
        {
            spectra::ui::widgets::skeleton_rows(6, 24.0f);
            spectra::ui::shell::end_panel();
            return;
        }

        ImGui::Dummy(ImVec2(0.0f, std::max(12.0f, ImGui::GetContentRegionAvail().y * 0.20f)));
        const std::string                            help      = no_nodes_text(domain_id());
        const spectra::ui::widgets::EmptyStateAction actions[] = {
            {.label = "Refresh graph", .id = "refresh", .primary = true},
        };
        const int action = spectra::ui::widgets::empty_state(ui::Icon::Broadcast,
                                                             "No topics detected",
                                                             help.c_str(),
                                                             actions);
        if (action == 0 && disc_)
        {
            disc_->refresh();
        }
        spectra::ui::shell::end_panel();
        return;
    }
    if (only_own_topics())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, field_colors::paused());
        ImGui::TextWrapped("%s", no_nodes_text(domain_id()).c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }
    if (row_font_size_ != ImGui::GetFontSize())
        row_height_ = card_height_ = 0.0f;
    row_font_size_ = ImGui::GetFontSize();
    const float footer_h =
        ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2.0f;
    const ImVec2 table_sz = {0.0f, std::max(64.0f, ImGui::GetContentRegionAvail().y - footer_h)};
    const bool   compact_list = ImGui::GetContentRegionAvail().x < 360.0f;
    if (favorite_rows_.empty() && flat_rows_.empty())
    {
        ImGui::BeginChild("##no_match", table_sz);
        ImGui::Dummy(ImVec2(0.0f, 24.0f));
        spectra::ui::widgets::empty_state(ui::Icon::Search,
                                          "No matching topics",
                                          "Try another search term or category filter.");
        ImGui::EndChild();
        note_rate_filter_candidates();
        draw_footer();
        spectra::ui::shell::end_panel();
        return;
    }
    if (compact_list)
    {
        draw_compact_topic_list(table_sz.y);
        report_shown_topics();
        note_rate_filter_candidates();
        draw_footer();
        spectra::ui::shell::end_panel();
        return;
    }

    // --- Column table ---
    constexpr ImGuiTableFlags kTableFlags =
        ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY
        | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;

    // The topic column keeps a readable width; the other columns are dropped, least useful first,
    // when the panel is too narrow for them.
    col_plan_ = plan_topic_columns(ImGui::GetContentRegionAvail().x,
                                   TopicColumnWants{.type = col_show_type_,
                                                    .hz   = col_show_hz_,
                                                    .pubs = col_show_pubs_,
                                                    .subs = col_show_subs_,
                                                    .bw   = col_show_bw_,
                                                    .age  = col_show_age_});

    // Topic plus the optional columns that fit.
    if (row_actions_ != col_plan_.actions)
        row_height_ = 0.0f;
    row_actions_     = col_plan_.actions;
    const int n_cols = 1 + (col_plan_.type ? 1 : 0) + (col_plan_.hz ? 1 : 0)
                       + (col_plan_.pubs ? 1 : 0) + (col_plan_.subs ? 1 : 0)
                       + (col_plan_.bw ? 1 : 0) + (col_plan_.age ? 1 : 0);

    spectra::ui::shell::push_data_table_style();
    if (!ImGui::BeginTable("##topics", n_cols, kTableFlags, table_sz))
    {
        spectra::ui::shell::pop_data_table_style();
        spectra::ui::shell::end_panel();
        return;
    }

    ImGui::TableSetupScrollFreeze(0, 1);   // freeze header row
    // The name column is the only stretching one, so it takes everything the fixed columns leave.
    ImGui::TableSetupColumn("Topic",
                            ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide,
                            1.0f);
    if (col_plan_.type)
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, kTopicColTypeW - 10.0f);
    if (col_plan_.hz)
        ImGui::TableSetupColumn("Hz", ImGuiTableColumnFlags_WidthFixed, kTopicColHzW - 10.0f);
    if (col_plan_.pubs)
        ImGui::TableSetupColumn("Pubs", ImGuiTableColumnFlags_WidthFixed, kTopicColPubsW - 10.0f);
    if (col_plan_.subs)
        ImGui::TableSetupColumn("Subs", ImGuiTableColumnFlags_WidthFixed, kTopicColSubsW - 10.0f);
    if (col_plan_.bw)
        ImGui::TableSetupColumn("BW", ImGuiTableColumnFlags_WidthFixed, kTopicColBwW - 10.0f);
    if (col_plan_.age)
        ImGui::TableSetupColumn("Age", ImGuiTableColumnFlags_WidthFixed, kTopicColAgeW - 10.0f);
    ImGui::TableHeadersRow();
    if (std::exchange(scroll_to_top_, false))
        ImGui::SetScrollY(0.0f);

    // --- Rows (already holding topics_mutex_) ---
    if (!favorite_rows_.empty())
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("%s Favorites", ui::icon_str(ui::Icon::Star));
        draw_visible(favorite_rows_, row_height_, &TopicListPanel::draw_topic_row);
    }

    if (group_by_namespace_)
    {
        // Root-level loose topics first (e.g. /rosout at "/"), then the namespace groups.
        draw_visible(root_rows_, row_height_, &TopicListPanel::draw_topic_row);
        for (const auto& ns : root_namespaces_)
            draw_namespace_node(ns, 0);
    }
    else
    {
        draw_visible(flat_rows_, row_height_, &TopicListPanel::draw_topic_row);
    }

    ImGui::EndTable();
    spectra::ui::shell::pop_data_table_style();

    // --- Status bar ---
    report_shown_topics();
    note_rate_filter_candidates();
    draw_footer();

    spectra::ui::shell::end_panel();
}

void TopicListPanel::draw_visible(const std::vector<size_t>& rows,
                                  float&                     height,
                                  void (TopicListPanel::*draw_one)(size_t))
{
    for (size_t i = 0; i < rows.size();)
    {
        // An expanded topic has a height of its own; the others are all alike.
        const auto expanded = [&](size_t row)
        { return is_topic_expanded(topics_[rows[row]].name); };
        if (expanded(i))
        {
            (this->*draw_one)(rows[i++]);
            continue;
        }
        size_t end = i + 1;
        while (end < rows.size() && !expanded(end))
            ++end;

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(end - i), height > 0.0f ? height : -1.0f);
        while (clipper.Step())
        {
            for (int k = clipper.DisplayStart; k < clipper.DisplayEnd; ++k)
                (this->*draw_one)(rows[i + static_cast<size_t>(k)]);
        }
        if (clipper.ItemsHeight > 0.0f)
            height = clipper.ItemsHeight;
        i = end;
    }
}

void TopicListPanel::draw_namespace_node(const std::string& ns, int /*depth*/)
{
    const auto it = ns_tree_.find(ns);
    if (it == ns_tree_.end() || !it->second.visible_in_subtree)
        return;
    const NamespaceNode& node = it->second;

    // Namespace header row spans all columns.
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);

    // Use SPECTRA_USE_IMGUI tree node.
    const ImGuiTreeNodeFlags tree_flags =
        ImGuiTreeNodeFlags_SpanFullWidth | ImGuiTreeNodeFlags_DefaultOpen;
    if (!ImGui::TreeNodeEx(node.label.c_str(), tree_flags))
        return;

    draw_visible(node.rows, row_height_, &TopicListPanel::draw_topic_row);
    for (const auto& child : node.children)
        draw_namespace_node(child, 0);
    ImGui::TreePop();
}

void TopicListPanel::draw_compact_topic_list(float height)
{
    const ImVec2 child_size(0.0f, std::max(64.0f, height));
    ImGui::BeginChild("##compact_topics",
                      child_size,
                      false,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (std::exchange(scroll_to_top_, false))
        ImGui::SetScrollY(0.0f);

    auto draw_section = [&](const char* label, const std::vector<size_t>& items)
    {
        if (items.empty())
            return;
        ImGui::TextDisabled("%s", label);
        ImGui::Spacing();
        draw_visible(items, card_height_, &TopicListPanel::draw_topic_card);
        ImGui::Spacing();
    };

    draw_section("Favorites", favorite_rows_);
    draw_section(favorite_rows_.empty() ? "Topics" : "All topics", flat_rows_);

    ImGui::Dummy(ImVec2(0.0f, spectra::ui::tokens::SPACE_2));
    ImGui::EndChild();
}

void TopicListPanel::draw_topic_card(size_t index)
{
    const TopicInfo&  info         = topics_[index];
    const RowStats&   stats        = row_stats_[index];
    const auto&       colors       = spectra::ui::theme();
    const float       width        = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float       line_h       = ImGui::GetTextLineHeight();
    const float       text_x       = line_h + 20.0f;   // behind the arrow and the dot
    const std::string display_name = fit_text(info.name, std::max(40.0f, width - text_x - 8.0f));
    // Two lines: the name, then the type and the rate beside the buttons.
    constexpr float kPad     = 4.0f;
    constexpr float kButtonH = 24.0f;
    const float     row_h    = kPad + line_h + std::max(line_h, kButtonH) + kPad;

    ImGui::PushID(info.name.c_str());
    const bool selected = (info.name == selected_topic_);
    const bool expanded = is_topic_expanded(info.name);

    const TopicRateState rate = rate_state(info);

    // The icon buttons lie on the card.
    ImGui::SetNextItemAllowOverlap();
    const bool pressed = ImGui::InvisibleButton("##topic_card", ImVec2(width, row_h));
    note_row_shown(info);
    const bool   hovered = ImGui::IsItemHovered();
    const ImVec2 min     = ImGui::GetItemRectMin();
    const ImVec2 max     = ImGui::GetItemRectMax();
    if (pressed)
    {
        selected_topic_ = info.name;
        if (select_cb_)
            select_cb_(info.name);
    }

    if (hovered && ImGui::IsMouseDoubleClicked(0) && plot_cb_)
        plot_cb_(info.name);

    if (ImGui::BeginPopupContextItem("##topic_card_context"))
    {
        if (ImGui::MenuItem("Copy topic name"))
            ImGui::SetClipboardText(info.name.c_str());
        if (!info.types.empty() && ImGui::MenuItem("Copy topic type"))
            ImGui::SetClipboardText(info.types.front().c_str());
        draw_measure_menu_item(info, rate);
        ImGui::EndPopup();
    }

    if (drag_drop_)
    {
        FieldDragPayload payload;
        payload.topic_name = info.name;
        payload.field_path = "";
        payload.type_name  = info.types.empty() ? "" : info.types.front();
        payload.label      = info.name;
        drag_drop_->begin_drag_source(payload);
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 bg = ImGui::ColorConvertFloat4ToU32(
        selected ? ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.18f)
        : hovered
            ? ImVec4(colors.bg_tertiary.r, colors.bg_tertiary.g, colors.bg_tertiary.b, 0.62f)
            : ImVec4(colors.bg_tertiary.r, colors.bg_tertiary.g, colors.bg_tertiary.b, 0.34f));
    dl->AddRectFilled(min, max, bg, spectra::ui::tokens::RADIUS_MD);
    dl->AddRect(min,
                max,
                ImGui::ColorConvertFloat4ToU32(ImVec4(colors.border_subtle.r,
                                                      colors.border_subtle.g,
                                                      colors.border_subtle.b,
                                                      selected ? 0.65f : 0.32f)),
                spectra::ui::tokens::RADIUS_MD);

    const bool   measured = rate == TopicRateState::Measured;
    const ImVec4 status_color =
        measured && stats.active ? field_colors::active() : field_colors::stale();
    const ImVec2 dot_center(min.x + line_h + 10.0f, min.y + kPad + line_h * 0.5f);
    if (measured)
        dl->AddCircleFilled(dot_center, 4.0f, ImGui::ColorConvertFloat4ToU32(status_color));
    else
        dl->AddCircle(dot_center, 4.0f, ImGui::ColorConvertFloat4ToU32(status_color));

    dl->AddText(
        ImVec2(min.x + text_x, min.y + kPad),
        ImGui::ColorConvertFloat4ToU32(
            ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, 1.0f)),
        display_name.c_str());

    std::string type_leaf = info.types.empty() ? "-" : info.types.front();
    const auto  slash     = type_leaf.rfind('/');
    if (slash != std::string::npos)
        type_leaf = type_leaf.substr(slash + 1);
    const std::string conflict  = type_conflict_text(info);
    const float       actions_w = 88.0f;
    const std::string meta      = fit_text(
        std::format("{}{}   {}",
                    conflict.empty() ? "" : "Several types: ",
                    type_leaf,
                    measured ? rate_text(rate, stats.displayed_hz) + " Hz" : "not measured"),
        std::max(48.0f, width - actions_w - text_x));
    const float button_y = min.y + kPad + line_h;
    dl->AddText(ImVec2(min.x + text_x, button_y + (kButtonH - line_h) * 0.5f),
                conflict.empty() ? spectra::ui::to_imu32(colors.text_tertiary, 0.92f)
                                 : spectra::ui::to_imu32(colors.warning, 1.0f),
                meta.c_str());

    // The arrow in front of the name shows the fields.
    ImGui::SetCursorScreenPos(ImVec2(min.x + 2.0f, min.y + kPad));
    if (ImGui::InvisibleButton("##card_fields", ImVec2(line_h, line_h)))
    {
        set_topic_expanded(info.name, !expanded);
        selected_topic_ = info.name;
        if (select_cb_)
            select_cb_(info.name);
    }
    const bool   arrow_hovered = ImGui::IsItemHovered();
    const char*  arrow    = ui::icon_str(expanded ? ui::Icon::ChevronDown : ui::Icon::ChevronRight);
    const ImVec2 arrow_sz = ImGui::CalcTextSize(arrow);
    dl->AddText(ImVec2(min.x + 2.0f + (line_h - arrow_sz.x) * 0.5f, min.y + kPad),
                spectra::ui::to_imu32(arrow_hovered ? colors.text_primary : colors.text_secondary),
                arrow);
    if (arrow_hovered)
        ImGui::SetTooltip("%s", expanded ? "Hide the fields" : "Show the fields");

    float button_x     = max.x - 8.0f;
    auto  place_button = [&]()
    {
        button_x -= 26.0f;
        ImGui::SetCursorScreenPos(ImVec2(button_x, button_y));
        button_x -= 2.0f;
    };

    if (plot_cb_)
    {
        place_button();
        if (spectra::ui::widgets::icon_button_small(ui::icon_str(ui::Icon::ChartLine),
                                                    "Quick plot"))
            plot_cb_(info.name);
    }
    if (toggle_favorite_cb_)
    {
        place_button();
        const bool fav = is_favorite(info.name);
        if (spectra::ui::widgets::icon_button_small(ui::icon_str(ui::Icon::Star),
                                                    fav ? "Remove favorite" : "Add favorite",
                                                    fav))
        {
            toggle_favorite_cb_(info.name);
            rows_dirty_ = true;
        }
    }
    if (echo_panel_)
    {
        place_button();
        if (spectra::ui::widgets::icon_button_small(ui::icon_str(ui::Icon::Command),
                                                    expanded ? "Hide inline echo" : "Quick echo",
                                                    expanded))
        {
            set_topic_expanded(info.name, !expanded);
            selected_topic_ = info.name;
            if (select_cb_)
                select_cb_(info.name);
        }
    }

    if (hovered && !arrow_hovered)
    {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(info.name.c_str());
        if (!info.types.empty())
            ImGui::TextDisabled("%s", info.types.front().c_str());
        if (!conflict.empty())
            ImGui::TextUnformatted(conflict.c_str());
        if (!measured)
            ImGui::TextDisabled("%s", rate_state_reason(rate));
        ImGui::EndTooltip();
    }

    ImGui::SetCursorScreenPos(ImVec2(min.x, max.y));
    if (is_topic_expanded(info.name))
    {
        ImGui::Dummy(ImVec2(width, 0.0f));
        ImGui::Indent(line_h);
        draw_field_tree(info.name, info.types.empty() ? std::string{} : info.types.front());
        ImGui::Unindent(line_h);
    }
    ImGui::Dummy(ImVec2(width, 1.0f));
    ImGui::PopID();
}

void TopicListPanel::draw_topic_row(size_t index)
{
    const TopicInfo& info  = topics_[index];
    const RowStats&  stats = row_stats_[index];

    ImGui::TableNextRow();

    // Column 0: Name
    ImGui::TableSetColumnIndex(0);

    const bool is_selected = (info.name == selected_topic_);
    const bool is_expanded = is_topic_expanded(info.name);
    if (is_selected)
    {
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1,
                               spectra::ui::to_imu32(spectra::ui::theme().accent, 0.25f));
    }

    // The icon buttons share the name cell; a narrow panel leaves the whole cell to the name.
    const int       button_count   = col_plan_.actions ? (plot_cb_ ? 1 : 0) + (echo_panel_ ? 1 : 0)
                                                     + (toggle_favorite_cb_ ? 1 : 0)
                                                       : 0;
    constexpr float kActionBtnSize = 24.0f;
    constexpr float kActionBtnGap  = 2.0f;
    const float     actions_w      = button_count > 0
                                         ? static_cast<float>(button_count) * kActionBtnSize
                                      + static_cast<float>(button_count - 1) * kActionBtnGap
                                         : 0.0f;

    // Expand/collapse toggle for the field tree (small triangle arrow).
    {
        ImGui::PushID((info.name + "#chevron").c_str());
        const char* arrow = is_expanded ? ui::icon_str(ui::Icon::ChevronDown)
                                        : ui::icon_str(ui::Icon::ChevronRight);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              spectra::ui::to_imvec4(spectra::ui::theme().hover_highlight));
        if (ImGui::SmallButton(arrow))
        {
            if (is_expanded)
            {
                set_topic_expanded(info.name, false);
            }
            else
            {
                set_topic_expanded(info.name, true);
                cached_echo_msgs_.erase(info.name);
                selected_topic_ = info.name;
                if (select_cb_)
                    select_cb_(info.name);
            }
        }
        ImGui::PopStyleColor(2);
        ImGui::PopID();
        ImGui::SameLine();
    }

    const TopicRateState rate     = rate_state(info);
    const bool           measured = rate == TopicRateState::Measured;
    if (measured)
    {
        ImGui::TextColored(stats.active ? field_colors::active() : field_colors::stale(),
                           "%s",
                           ui::icon_str(ui::Icon::Circle));
    }
    else
    {
        // A hollow dot, the size of the icon: nothing is known about this topic.
        const float  size = ImGui::CalcTextSize(ui::icon_str(ui::Icon::Circle)).x;
        const float  h    = ImGui::GetTextLineHeight();
        const ImVec2 p    = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddCircle(
            ImVec2(p.x + size * 0.5f, p.y + h * 0.5f),
            size * 0.3f,
            ImGui::ColorConvertFloat4ToU32(field_colors::stale()));
        ImGui::Dummy(ImVec2(size, h));
    }
    ImGui::SameLine();

    const float text_x        = ImGui::GetCursorPosX();
    const float avail_w       = std::max(0.0f, ImGui::GetContentRegionAvail().x);
    const float actions_right = text_x + avail_w;
    const float name_w        = std::max(16.0f, avail_w - actions_w - 4.0f);

    auto [ns, leaf] = split_namespace(info.name);
    (void)ns;
    const std::string display_name =
        fit_text(group_by_namespace_ ? leaf : info.name, std::max(8.0f, name_w - 4.0f));

    const bool clicked = ImGui::Selectable(display_name.c_str(), is_selected, 0, ImVec2(name_w, 0));
    note_row_shown(info);
    if (clicked)
    {
        selected_topic_ = info.name;
        if (select_cb_)
            select_cb_(info.name);
    }
    FieldDragPayload row_payload;
    if (drag_drop_)
    {
        row_payload.topic_name = info.name;
        row_payload.field_path = "";
        row_payload.type_name  = info.types.empty() ? "" : info.types[0];
        row_payload.label      = info.name;
        drag_drop_->begin_drag_source(row_payload);
    }

    if (ImGui::BeginPopupContextItem("##topic_row_context"))
    {
        if (drag_drop_)
        {
            drag_drop_->draw_context_menu_items(row_payload);
            ImGui::Separator();
        }
        if (ImGui::MenuItem("Copy topic name"))
            ImGui::SetClipboardText(info.name.c_str());
        if (!info.types.empty() && ImGui::MenuItem("Copy topic type"))
            ImGui::SetClipboardText(info.types.front().c_str());
        draw_measure_menu_item(info, rate);
        ImGui::EndPopup();
    }

    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
    {
        if (plot_cb_)
            plot_cb_(info.name);
    }

    const bool name_hovered = ImGui::IsItemHovered();

    if (button_count > 0)
    {
        ImGui::SameLine(0.0f, 4.0f);
        const float actions_x = actions_right - actions_w;
        if (std::abs(ImGui::GetCursorPosX() - actions_x) > 0.5f)
            ImGui::SetCursorPosX(actions_x);
        ImGui::PushID(info.name.c_str());
        if (echo_panel_)
        {
            if (spectra::ui::widgets::icon_button_small(
                    ui::icon_str(ui::Icon::Command),
                    is_expanded ? "Hide inline echo" : "Quick echo",
                    is_expanded))
            {
                const bool next = !is_topic_expanded(info.name);
                set_topic_expanded(info.name, next);
                selected_topic_ = info.name;
                if (select_cb_)
                    select_cb_(info.name);
            }
            if (plot_cb_ || toggle_favorite_cb_)
                ImGui::SameLine(0.0f, 2.0f);
        }
        if (toggle_favorite_cb_)
        {
            const bool fav = is_favorite(info.name);
            if (spectra::ui::widgets::icon_button_small(ui::icon_str(ui::Icon::Star),
                                                        fav ? "Remove favorite" : "Add favorite",
                                                        fav))
            {
                toggle_favorite_cb_(info.name);
                rows_dirty_ = true;
            }
            if (plot_cb_)
                ImGui::SameLine(0.0f, 2.0f);
        }
        if (plot_cb_)
        {
            if (spectra::ui::widgets::icon_button_small(ui::icon_str(ui::Icon::ChartLine),
                                                        "Quick plot (default numeric field)"))
                plot_cb_(info.name);
        }
        ImGui::PopID();
    }

    if (name_hovered)
    {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(info.name.c_str());
        if (!info.types.empty())
            ImGui::TextDisabled("%s", info.types[0].c_str());
        ImGui::EndTooltip();
    }

    // Column 1: Type (first type, abbreviated + colored).
    int next_col = 1;
    if (col_plan_.type)
    {
        ImGui::TableSetColumnIndex(next_col++);
        if (!info.types.empty())
        {
            const std::string& t         = info.types[0];
            const ImVec4       tc        = topic_type_color(t);
            const auto         slash     = t.rfind('/');
            std::string        leaf_type = (slash != std::string::npos) ? t.substr(slash + 1) : t;
            const float        mark_w    = info.types.size() > 1 ? 20.0f : 0.0f;
            const float type_w = std::max(16.0f, ImGui::GetContentRegionAvail().x - 2.0f - mark_w);
            leaf_type          = fit_text(leaf_type, type_w);
            ImGui::TextColored(tc, "%s", leaf_type.c_str());
            draw_type_conflict(info);
        }
        else
        {
            ImGui::TextDisabled("-");
        }
    }

    // Column: Hz + sparkline.
    if (col_plan_.hz)
    {
        ImGui::TableSetColumnIndex(next_col++);
        const float       col_w   = ImGui::GetContentRegionAvail().x;
        const float       spark_w = std::min(col_w * 0.5f, 36.0f);
        const float       spark_h = ImGui::GetTextLineHeight() * 0.85f;
        const std::string hz_str  = rate_text(rate, stats.displayed_hz);
        if (rate == TopicRateState::LargeType && measure_cb_)
        {
            ImGui::PushID(info.name.c_str());
            if (ImGui::SmallButton("Measure"))
                measure_cb_(info.name, true);
            ImGui::PopID();
        }
        else if (measured && stats.displayed_hz > 0.0)
        {
            ImGui::TextUnformatted(hz_str.c_str());
        }
        else
        {
            ImGui::TextDisabled("%s", hz_str.c_str());
        }
        if (!measured && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", rate_state_reason(rate));
        if (!stats.hz_history.empty() && spark_w > 4.0f)
        {
            ImGui::SameLine(0.0f, 4.0f);
            draw_hz_sparkline(stats.hz_history, spark_w, spark_h);
        }
    }

    // Column: Pubs.
    if (col_plan_.pubs)
    {
        ImGui::TableSetColumnIndex(next_col++);
        ImGui::TextUnformatted(
            endpoint_text(info, info.publisher_count, info.local_publisher_count).c_str());
    }

    // Column: Subs.
    if (col_plan_.subs)
    {
        ImGui::TableSetColumnIndex(next_col++);
        ImGui::TextUnformatted(
            endpoint_text(info, info.subscriber_count, info.local_subscriber_count).c_str());
    }

    // Column: BW.
    if (col_plan_.bw)
    {
        ImGui::TableSetColumnIndex(next_col++);
        const std::string bw_str = !measured                   ? "-"
                                   : stats.bandwidth_bps > 0.0 ? format_bw(stats.bandwidth_bps)
                                                               : "0 B/s";
        if (measured && stats.bandwidth_bps > 0.0)
            ImGui::TextUnformatted(bw_str.c_str());
        else
            ImGui::TextDisabled("%s", bw_str.c_str());
    }

    if (col_plan_.age)
    {
        ImGui::TableSetColumnIndex(next_col++);
        // The age of the last message seen says nothing once nobody listens.
        const std::string age_str = measured ? format_age(stats.age_ns) : "-";
        if (measured && stats.active)
            ImGui::TextUnformatted(age_str.c_str());
        else
            ImGui::TextDisabled("%s", age_str.c_str());
    }

    // --- Field tree expansion (rqt-style) ---
    if (is_expanded)
    {
        // Full-width row for the tree.
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Indent(24.0f);
        draw_field_tree(info.name, info.types.empty() ? std::string{} : info.types.front());
        ImGui::Unindent(24.0f);
    }
}

bool TopicListPanel::is_topic_expanded(const std::string& topic_name) const
{
    return expanded_echo_topics_.find(topic_name) != expanded_echo_topics_.end();
}

void TopicListPanel::set_topic_expanded(const std::string& topic_name, bool expanded)
{
    if (expanded)
    {
        expanded_echo_topics_.insert(topic_name);
    }
    else
    {
        expanded_echo_topics_.erase(topic_name);
        cached_echo_msgs_.erase(topic_name);
        inline_echoes_.erase(topic_name);
    }
}

// ---------------------------------------------------------------------------
// draw_field_tree — render the schema's fields, with last values if known
// ---------------------------------------------------------------------------

void TopicListPanel::draw_field_tree(const std::string& topic_name, const std::string& type_name)
{
    const MessageSchema* schema = type_name.empty() ? nullptr : schema_for_type(type_name);
    if (!schema)
    {
        ImGui::TextDisabled("%s", schema_error_text(type_name).c_str());
        return;
    }

    // Refresh the cached message.  An echo subscribes for as long as its messages are used
    // here.  Listing the fields of an image is no reason to receive the images.
    values_are_old_ = true;
    if (TopicEchoPanel* echo = echo_for(topic_name, type_name))
    {
        if (!is_large_message_type(type_name))
            echo->note_shown();
        if (auto latest = echo->latest_message())
        {
            cached_echo_msgs_[topic_name] = std::move(latest);
            values_are_old_               = false;
        }
    }

    std::unordered_map<std::string, const EchoFieldValue*> values;
    const auto                                             it = cached_echo_msgs_.find(topic_name);
    if (it != cached_echo_msgs_.end() && it->second)
    {
        for (const auto& fv : it->second->fields)
            values.emplace(fv.path, &fv);
        if (values_are_old_)
        {
            const auto received_ns = static_cast<int64_t>(it->second->wall_time_s * 1e9);
            ImGui::TextDisabled("Not updated: values from %s ago. Select the topic to follow it.",
                                format_age(std::max<int64_t>(0, now_ns() - received_ns)).c_str());
        }
    }

    ImGui::PushID(topic_name.c_str());
    for (const auto& field : schema->fields)
        draw_schema_field(topic_name, type_name, field, values);
    ImGui::PopID();
}

// ---------------------------------------------------------------------------
// draw_schema_field — render one field node of the field tree
// ---------------------------------------------------------------------------

void TopicListPanel::draw_schema_field(
    const std::string&                                            topic_name,
    const std::string&                                            type_name,
    const FieldDescriptor&                                        field,
    const std::unordered_map<std::string, const EchoFieldValue*>& values)
{
    const auto            found = values.find(field.full_path);
    const EchoFieldValue* value = found != values.end() ? found->second : nullptr;

    ImGui::PushID(field.full_path.c_str());

    if (field.is_array)
    {
        // Fixed arrays know their length; dynamic ones only once a message arrived.
        std::optional<size_t> known_length;
        if (field.is_dynamic_array && value && value->kind == EchoFieldValue::Kind::ArrayHead)
            known_length = static_cast<size_t>(std::max(value->array_len, 0));

        std::string length = "?";
        if (!field.is_dynamic_array)
            length = std::to_string(field.array_size);
        else if (known_length)
            length = std::to_string(*known_length);

        const bool message_elements = field.type == FieldType::Message && !field.children.empty();
        const bool numeric_elements = field.children.empty() && is_numeric(field.type);

        if (!message_elements && !numeric_elements)
        {
            // Strings and the like: nothing to plot.
            ImGui::BeginDisabled();
            ImGui::TextColored(field_colors::array(),
                               "%s  [%s] %s",
                               field.name.c_str(),
                               length.c_str(),
                               field_type_name(field.type));
            ImGui::EndDisabled();
        }
        else
        {
            // One row per element: "position[3]" plots like any other number.
            const ArrayElementPlan plan = plan_array_elements(
                field.is_dynamic_array,
                field.array_size,
                known_length,
                message_elements ? kMaxTreeMessageArrayElements : kMaxTreeArrayElements);

            ImGui::PushStyleColor(ImGuiCol_Text, field_colors::array());
            const bool open = ImGui::TreeNodeEx("##array",
                                                ImGuiTreeNodeFlags_SpanFullWidth,
                                                "%s  [%s]",
                                                field.name.c_str(),
                                                length.c_str());
            ImGui::PopStyleColor();
            if (open)
            {
                for (size_t i = 0; i < plan.count; ++i)
                {
                    const std::string element_path = array_element_path(field.full_path, i);
                    if (numeric_elements)
                    {
                        FieldDescriptor element  = field;
                        element.name             = "[" + std::to_string(i) + "]";
                        element.full_path        = element_path;
                        element.is_array         = false;
                        element.is_dynamic_array = false;
                        element.array_size       = 0;
                        draw_schema_field(topic_name, type_name, element, values);
                    }
                    else
                    {
                        ImGui::PushID(static_cast<int>(i));
                        ImGui::PushStyleColor(ImGuiCol_Text, field_colors::nested());
                        const bool element_open =
                            ImGui::TreeNodeEx("##element",
                                              ImGuiTreeNodeFlags_SpanFullWidth,
                                              "[%zu]",
                                              i);
                        ImGui::PopStyleColor();
                        if (element_open)
                        {
                            for (const auto& child : field.children)
                            {
                                draw_schema_field(topic_name,
                                                  type_name,
                                                  with_path_prefix(child,
                                                                   field.full_path + ".",
                                                                   element_path + "."),
                                                  values);
                            }
                            ImGui::TreePop();
                        }
                        ImGui::PopID();
                    }
                }
                if (plan.truncated)
                {
                    ImGui::TextDisabled("... %zu more (write the index by hand: %s[%zu])",
                                        plan.total - plan.count,
                                        field.full_path.c_str(),
                                        plan.count);
                }
                else if (!plan.length_known)
                {
                    ImGui::TextDisabled("first %zu shown; the length is known once a message "
                                        "arrives",
                                        plan.count);
                }
                ImGui::TreePop();
            }
        }
    }
    else if (!field.children.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, field_colors::nested());
        const bool open =
            ImGui::TreeNodeEx("##nested",
                              ImGuiTreeNodeFlags_SpanFullWidth | ImGuiTreeNodeFlags_DefaultOpen,
                              "%s",
                              field.name.c_str());
        ImGui::PopStyleColor();
        if (open)
        {
            for (const auto& child : field.children)
                draw_schema_field(topic_name, type_name, child, values);
            ImGui::TreePop();
        }
    }
    else
    {
        if (field.is_numeric_leaf())
        {
            ImGui::Selectable(
                "##field",
                false,
                ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_SpanAllColumns,
                ImVec2(0, ImGui::GetTextLineHeight()));
            FieldDragPayload field_payload;
            if (drag_drop_)
            {
                field_payload.topic_name = topic_name;
                field_payload.field_path = field.full_path;
                field_payload.type_name  = type_name;
                field_payload.label = FieldDragPayload::make_label(topic_name, field.full_path);
                drag_drop_->begin_drag_source(field_payload);
            }

            if (ImGui::BeginPopupContextItem("##field_context"))
            {
                if (drag_drop_)
                {
                    drag_drop_->draw_context_menu_items(field_payload);
                    ImGui::Separator();
                }
                if (ImGui::MenuItem("Copy field path"))
                    ImGui::SetClipboardText(field.full_path.c_str());
                if (ImGui::MenuItem("Copy topic name"))
                    ImGui::SetClipboardText(topic_name.c_str());
                ImGui::EndPopup();
            }

            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0) && field_plot_cb_)
                field_plot_cb_(topic_name, field.full_path, type_name);

            ImGui::SameLine();
        }

        ImGui::TextUnformatted(field.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", field_type_name(field.type));

        if (value
            && (value->kind == EchoFieldValue::Kind::Numeric
                || value->kind == EchoFieldValue::Kind::ArrayElement))
        {
            ImGui::SameLine();
            ImGui::TextColored(values_are_old_ ? field_colors::stale() : field_colors::number(),
                               "%s",
                               TopicEchoPanel::field_value_text(*value).c_str());
        }
        else if (value && value->kind == EchoFieldValue::Kind::Text)
        {
            ImGui::SameLine();
            ImGui::TextColored(values_are_old_ ? field_colors::stale() : field_colors::text(),
                               "\"%s\"",
                               TopicEchoPanel::field_value_text(*value, 128).c_str());
        }
    }

    ImGui::PopID();
}

#else   // !SPECTRA_USE_IMGUI

void TopicListPanel::draw(bool* /*p_open*/) {}
void TopicListPanel::draw_namespace_node(const std::string& /*ns*/, int /*depth*/) {}
void TopicListPanel::draw_topic_row(size_t /*index*/) {}
void TopicListPanel::draw_field_tree(const std::string& /*topic_name*/,
                                     const std::string& /*type_name*/)
{
}
void TopicListPanel::draw_schema_field(
    const std::string& /*topic_name*/,
    const std::string& /*type_name*/,
    const FieldDescriptor& /*field*/,
    const std::unordered_map<std::string, const EchoFieldValue*>& /*values*/)
{
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra::adapters::ros2
