#include "tf/tf_buffer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>

namespace spectra::adapters::ros2
{

namespace
{
uint64_t steady_now_ns()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

spectra::quat make_quat(double x, double y, double z, double w)
{
    return spectra::quat{
        static_cast<float>(x),
        static_cast<float>(y),
        static_cast<float>(z),
        static_cast<float>(w),
    };
}

// What is wrong with the numbers of a transform; null: nothing.
const char* transform_problem(const TransformStamp& ts)
{
    const double values[]{ts.tx, ts.ty, ts.tz, ts.qx, ts.qy, ts.qz, ts.qw};
    if (std::any_of(std::begin(values), std::end(values), [](double v) { return std::isnan(v); }))
        return "NaN";
    if (std::any_of(std::begin(values), std::end(values), [](double v) { return std::isinf(v); }))
        return "infinite";
    if (ts.qx * ts.qx + ts.qy * ts.qy + ts.qz * ts.qz + ts.qw * ts.qw < 1e-12)
        return "rotation 0 0 0 0";
    return nullptr;
}
}   // namespace

void TfFrameStats::push(uint64_t now_ns, uint64_t stale_threshold_ms, uint64_t hz_window_ns)
{
    // A bag played again from an earlier time: what came later does not count.
    if (!recv_timestamps_ns.empty() && now_ns + hz_window_ns < recv_timestamps_ns.back())
        recv_timestamps_ns.clear();
    recv_timestamps_ns.push_back(now_ns);
    const uint64_t window_start = now_ns > hz_window_ns ? now_ns - hz_window_ns : 0;
    while (!recv_timestamps_ns.empty() && recv_timestamps_ns.front() < window_start)
        recv_timestamps_ns.pop_front();
    ever_received = true;
    stale         = false;
    (void)stale_threshold_ms;
}

void TfFrameStats::compute(uint64_t now_ns, uint64_t stale_threshold_ms, uint64_t hz_window_ns)
{
    const uint64_t window_start = now_ns > hz_window_ns ? now_ns - hz_window_ns : 0;
    while (!recv_timestamps_ns.empty() && recv_timestamps_ns.front() < window_start)
        recv_timestamps_ns.pop_front();

    const double window_s = static_cast<double>(hz_window_ns) / 1e9;
    hz = window_s > 0.0 ? static_cast<double>(recv_timestamps_ns.size()) / window_s : 0.0;

    if (ever_received)
    {
        const uint64_t last = last_transform.recv_ns;
        age_ms              = now_ns >= last ? (now_ns - last) / 1'000'000ULL : 0ULL;
    }
    else
    {
        age_ms = 0;
    }

    stale = !is_static && ever_received && age_ms > stale_threshold_ms;
}

void TfBuffer::inject_transform(const TransformStamp& ts)
{
    const std::string parent_frame = normalize_frame_id(ts.parent_frame);
    const std::string child_frame  = normalize_frame_id(ts.child_frame);
    if (parent_frame.empty() || child_frame.empty() || parent_frame == child_frame)
        return;

    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t              recv_ns = ts.recv_ns != 0 ? ts.recv_ns : now_unlocked();
    ++update_count_;

    if (const char* problem = transform_problem(ts))
    {
        auto& stats    = frames_[child_frame];
        stats.frame_id = child_frame;
        stats.refused  = std::string("invalid transform (") + problem + ") from " + parent_frame;
        return;
    }

    TimedTransform timed;
    timed.stamp_ns  = ts.stamp_ns;
    timed.transform = stamp_to_transform(ts);
    timed.is_static = ts.is_static;

    auto& history = history_by_child_[child_frame];
    // An unstamped sample cannot be ordered in time: keep only the latest.  After time went
    // back, the newest sample would hide all that follow.
    const bool time_went_back =
        !history.empty() && timed.stamp_ns + kTimeJumpNs < history.back().stamp_ns;
    if (timed.is_static || timed.stamp_ns == 0 || time_went_back)
    {
        history.clear();
        history.push_back(timed);
    }
    else
    {
        const auto insert_it = std::upper_bound(history.begin(),
                                                history.end(),
                                                timed.stamp_ns,
                                                [](uint64_t stamp, const TimedTransform& item)
                                                { return stamp < item.stamp_ns; });
        history.insert(insert_it, timed);
        prune_history_unlocked(child_frame);
    }

    TransformStamp raw_stamp = ts;
    raw_stamp.parent_frame   = parent_frame;
    raw_stamp.child_frame    = child_frame;
    raw_stamp.recv_ns        = recv_ns;

    auto& stats           = frames_[child_frame];
    stats.frame_id        = child_frame;
    stats.parent_frame_id = parent_frame;
    stats.is_static       = timed.is_static;
    stats.last_transform  = raw_stamp;
    stats.refused.clear();
    stats.push(recv_ns, stale_threshold_ms_, hz_window_ms_ * 1'000'000ULL);

    auto& parent_stats    = frames_[parent_frame];
    parent_stats.frame_id = parent_frame;

    const auto parent_it = parent_of_.find(child_frame);
    if (parent_it == parent_of_.end() || parent_it->second != parent_frame)
    {
        parent_of_[child_frame] = parent_frame;
        rebuild_tree_unlocked();
    }
}

size_t TfBuffer::recv_timestamp_count(const std::string& frame_id) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto                  it = frames_.find(normalize_frame_id(frame_id));
    return it != frames_.end() ? it->second.recv_timestamps_ns.size() : 0;
}

uint64_t TfBuffer::tree_rebuild_count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return tree_rebuild_count_;
}

uint64_t TfBuffer::update_count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return update_count_;
}

std::string TfBuffer::main_root() const
{
    std::lock_guard<std::mutex>             lock(mutex_);
    std::unordered_map<std::string, size_t> below;
    for (const auto& [frame, stats] : frames_)
    {
        const std::vector<std::string> chain = chain_to_root_unlocked(frame);
        if (!chain.empty())
            ++below[chain.back()];
    }
    std::string root;
    size_t      most = 0;
    for (const auto& [name, count] : below)
    {
        if (count > most || (count == most && name < root))
        {
            root = name;
            most = count;
        }
    }
    return root;
}

void TfBuffer::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    frames_.clear();
    parent_of_.clear();
    children_of_.clear();
    history_by_child_.clear();
    ++tree_rebuild_count_;
}

void TfBuffer::clear_dynamic()
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(parent_of_,
                  [this](const auto& edge) { return !frames_.at(edge.first).is_static; });
    std::erase_if(history_by_child_,
                  [this](const auto& entry) { return !parent_of_.contains(entry.first); });
    rebuild_tree_unlocked();
    std::erase_if(
        frames_,
        [this](const auto& entry)
        { return !parent_of_.contains(entry.first) && !children_of_.contains(entry.first); });
    for (auto& [name, stats] : frames_)
    {
        if (parent_of_.contains(name))
            continue;
        stats          = {};   // now a root
        stats.frame_id = name;
    }
}

void TfBuffer::set_playback_time_ns(uint64_t now_ns)
{
    std::lock_guard<std::mutex> lock(mutex_);
    playback_ns_ = now_ns;
}

uint64_t TfBuffer::now_unlocked() const
{
    return playback_ns_ != 0 ? playback_ns_ : steady_now_ns();
}

void TfBuffer::set_stale_threshold_ms(uint64_t ms)
{
    std::lock_guard<std::mutex> lock(mutex_);
    stale_threshold_ms_ = ms;
}

uint64_t TfBuffer::stale_threshold_ms() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return stale_threshold_ms_;
}

void TfBuffer::set_hz_window_ms(uint64_t ms)
{
    std::lock_guard<std::mutex> lock(mutex_);
    hz_window_ms_ = ms;
}

uint64_t TfBuffer::hz_window_ms() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return hz_window_ms_;
}

void TfBuffer::set_cache_duration_s(double seconds)
{
    std::lock_guard<std::mutex> lock(mutex_);
    cache_duration_ns_ = seconds > 0.0 ? static_cast<uint64_t>(seconds * 1e9) : 0ULL;
    for (const auto& [child_frame, _] : history_by_child_)
        prune_history_unlocked(child_frame);
}

double TfBuffer::cache_duration_s() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<double>(cache_duration_ns_) / 1e9;
}

size_t TfBuffer::frame_count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return frames_.size();
}

bool TfBuffer::has_frame(const std::string& frame_id) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return frames_.find(normalize_frame_id(frame_id)) != frames_.end();
}

TfTreeSnapshot TfBuffer::snapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);

    TfTreeSnapshot snapshot;
    snapshot.snapshot_ns        = now_unlocked();
    const uint64_t hz_window_ns = hz_window_ms_ * 1'000'000ULL;

    for (const auto& [_, stats] : frames_)
    {
        TfFrameStats copy = stats;
        copy.compute(snapshot.snapshot_ns, stale_threshold_ms_, hz_window_ns);
        snapshot.frames.push_back(std::move(copy));
    }

    std::sort(snapshot.frames.begin(),
              snapshot.frames.end(),
              [](const TfFrameStats& a, const TfFrameStats& b) { return a.frame_id < b.frame_id; });

    for (const auto& frame : snapshot.frames)
    {
        if (!frame.parent_frame_id.empty())
            snapshot.children[frame.parent_frame_id].push_back(frame.frame_id);
    }
    for (auto& [_, children] : snapshot.children)
        std::sort(children.begin(), children.end());

    for (const auto& frame : snapshot.frames)
    {
        const bool has_parent =
            !frame.parent_frame_id.empty() && frames_.find(frame.parent_frame_id) != frames_.end();
        if (!has_parent)
            snapshot.roots.push_back(frame.frame_id);

        if (frame.is_static)
            ++snapshot.static_frames;
        else if (frame.ever_received)
            ++snapshot.dynamic_frames;
        if (frame.stale)
            ++snapshot.stale_frames;
    }

    std::sort(snapshot.roots.begin(), snapshot.roots.end());

    // A frame has one parent, so the way up from it ends at a root or goes round in a loop.
    std::unordered_map<std::string, size_t> reached_from;
    for (size_t start = 0; start < snapshot.frames.size(); ++start)
    {
        std::vector<std::string> way_up;
        std::string              name = snapshot.frames[start].frame_id;
        while (!name.empty() && reached_from.emplace(name, start).second)
        {
            way_up.push_back(name);
            const auto it = frames_.find(name);
            name          = it != frames_.end() ? it->second.parent_frame_id : std::string();
        }
        if (name.empty() || reached_from.at(name) != start)
            continue;

        std::vector<std::string> loop(std::find(way_up.begin(), way_up.end(), name), way_up.end());
        std::reverse(loop.begin(), loop.end());
        std::rotate(loop.begin(), std::min_element(loop.begin(), loop.end()), loop.end());
        snapshot.loops.push_back(std::move(loop));
    }
    std::sort(snapshot.loops.begin(), snapshot.loops.end());

    snapshot.total_frames = static_cast<uint32_t>(snapshot.frames.size());
    return snapshot;
}

template <typename Sample>
bool TfBuffer::compose_chain_unlocked(const std::string&  source,
                                      const std::string&  target,
                                      const Sample&       sample,
                                      spectra::Transform& out,
                                      std::string&        error) const
{
    if (frames_.find(source) == frames_.end())
    {
        error = "Unknown source frame: " + source;
        return false;
    }
    if (frames_.find(target) == frames_.end())
    {
        error = "Unknown target frame: " + target;
        return false;
    }

    const auto source_chain = chain_to_root_unlocked(source);
    const auto target_chain = chain_to_root_unlocked(target);

    std::unordered_map<std::string, size_t> source_index;
    for (size_t i = 0; i < source_chain.size(); ++i)
        source_index[source_chain[i]] = i;

    std::string lca;
    size_t      target_lca_index = 0;
    for (size_t i = 0; i < target_chain.size(); ++i)
    {
        if (source_index.find(target_chain[i]) != source_index.end())
        {
            lca              = target_chain[i];
            target_lca_index = i;
            break;
        }
    }

    if (lca.empty())
    {
        error = "No common ancestor between '" + source + "' and '" + target + "'";
        return false;
    }

    const size_t       source_lca_index = source_index[lca];
    spectra::Transform source_to_lca;
    for (size_t i = 0; i < source_lca_index; ++i)
    {
        const std::string& child_frame = source_chain[i];
        const auto         sampled     = sample(child_frame);
        if (!sampled.has_value())
        {
            error = "No transform sample available for '" + child_frame + "'";
            return false;
        }
        source_to_lca = source_to_lca.compose(sampled->transform.inverse());
    }

    spectra::Transform lca_to_target;
    for (size_t i = target_lca_index; i > 0; --i)
    {
        const std::string& child_frame = target_chain[i - 1];
        const auto         sampled     = sample(child_frame);
        if (!sampled.has_value())
        {
            error = "No transform sample available for '" + child_frame + "'";
            return false;
        }
        lca_to_target = lca_to_target.compose(sampled->transform);
    }

    out = source_to_lca.compose(lca_to_target);
    return true;
}

TransformResult TfBuffer::lookup_transform(const std::string& source_frame,
                                           const std::string& target_frame,
                                           uint64_t           lookup_time_ns) const
{
    TransformResult result;

    const std::string source = normalize_frame_id(source_frame);
    const std::string target = normalize_frame_id(target_frame);
    if (source.empty() || target.empty())
    {
        result.error = "source and target frames must be non-empty";
        return result;
    }

    if (source == target)
    {
        result.ok = true;
        result.qw = 1.0;
        return result;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    spectra::Transform          transform;
    if (!compose_chain_unlocked(
            source,
            target,
            [&](const std::string& child) { return sample_edge_unlocked(child, lookup_time_ns); },
            transform,
            result.error))
        return result;
    return to_result(transform);
}

NearestTransform TfBuffer::lookup_nearest(const std::string& source_frame,
                                          const std::string& target_frame,
                                          uint64_t           lookup_time_ns) const
{
    NearestTransform result;

    const std::string source = normalize_frame_id(source_frame);
    const std::string target = normalize_frame_id(target_frame);
    if (source.empty() || target.empty())
    {
        result.error = "source and target frames must be non-empty";
        return result;
    }
    if (source == target)
    {
        result.ok = true;
        return result;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto sample = [&](const std::string& child) -> std::optional<TimedTransform>
    {
        const auto it = history_by_child_.find(child);
        if (it == history_by_child_.end() || it->second.empty())
            return std::nullopt;

        // Static and unstamped transforms hold for any time.
        const auto& history = it->second;
        const auto& newest  = history.back();
        if (lookup_time_ns == 0 || newest.is_static || newest.stamp_ns == 0)
            return newest;
        if (lookup_time_ns > newest.stamp_ns)
        {
            result.time_error_ns = std::max(result.time_error_ns, lookup_time_ns - newest.stamp_ns);
            result.can_improve   = true;
            return newest;
        }
        if (lookup_time_ns < history.front().stamp_ns)
        {
            result.time_error_ns =
                std::max(result.time_error_ns, history.front().stamp_ns - lookup_time_ns);
            return history.front();
        }
        return sample_edge_unlocked(child, lookup_time_ns);
    };
    result.ok = compose_chain_unlocked(source, target, sample, result.transform, result.error);
    return result;
}

bool TfBuffer::can_transform(const std::string& source_frame,
                             const std::string& target_frame,
                             uint64_t           lookup_time_ns) const
{
    return lookup_transform(source_frame, target_frame, lookup_time_ns).ok;
}

std::vector<std::string> TfBuffer::all_frames() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string>    names;
    names.reserve(frames_.size());
    for (const auto& [name, _] : frames_)
        names.push_back(name);
    std::sort(names.begin(), names.end());
    return names;
}

void TfBuffer::rebuild_tree_unlocked()
{
    ++tree_rebuild_count_;
    children_of_.clear();
    for (const auto& [child_frame, parent_frame] : parent_of_)
        children_of_[parent_frame].push_back(child_frame);

    for (auto& [_, children] : children_of_)
        std::sort(children.begin(), children.end());
}

void TfBuffer::prune_history_unlocked(const std::string& child_frame)
{
    if (cache_duration_ns_ == 0)
        return;

    auto it = history_by_child_.find(child_frame);
    if (it == history_by_child_.end() || it->second.empty() || it->second.back().is_static)
        return;

    const uint64_t newest = it->second.back().stamp_ns;
    const uint64_t cutoff = newest > cache_duration_ns_ ? newest - cache_duration_ns_ : 0;
    while (it->second.size() > 1 && it->second.front().stamp_ns < cutoff)
        it->second.pop_front();
}

std::vector<std::string> TfBuffer::chain_to_root_unlocked(const std::string& frame) const
{
    std::vector<std::string> chain;
    std::string              current   = frame;
    const size_t             max_depth = frames_.size() + 1;
    while (!current.empty() && chain.size() < max_depth)
    {
        chain.push_back(current);
        const auto it = parent_of_.find(current);
        if (it == parent_of_.end())
            break;
        current = it->second;
    }
    return chain;
}

std::optional<TfBuffer::TimedTransform> TfBuffer::sample_edge_unlocked(
    const std::string& child_frame,
    uint64_t           lookup_time_ns) const
{
    const auto it = history_by_child_.find(child_frame);
    if (it == history_by_child_.end() || it->second.empty())
        return std::nullopt;

    const auto& history = it->second;
    if (lookup_time_ns == 0 || history.size() == 1 || history.back().is_static)
        return history.back();

    if (lookup_time_ns < history.front().stamp_ns || lookup_time_ns > history.back().stamp_ns)
        return std::nullopt;

    const auto upper = std::lower_bound(history.begin(),
                                        history.end(),
                                        lookup_time_ns,
                                        [](const TimedTransform& item, uint64_t stamp)
                                        { return item.stamp_ns < stamp; });

    if (upper == history.begin())
        return *upper;
    if (upper == history.end())
        return history.back();
    if (upper->stamp_ns == lookup_time_ns)
        return *upper;

    const auto&    before  = *(upper - 1);
    const auto&    after   = *upper;
    const uint64_t span_ns = after.stamp_ns - before.stamp_ns;
    if (span_ns == 0)
        return after;

    const auto t = static_cast<float>(static_cast<double>(lookup_time_ns - before.stamp_ns)
                                      / static_cast<double>(span_ns));

    TimedTransform interpolated;
    interpolated.stamp_ns  = lookup_time_ns;
    interpolated.is_static = false;
    interpolated.transform = spectra::Transform::lerp(before.transform, after.transform, t);
    return interpolated;
}

TransformStamp TfBuffer::timed_to_stamp(const std::string&    parent_frame,
                                        const std::string&    child_frame,
                                        const TimedTransform& timed)
{
    TransformStamp stamp;
    stamp.parent_frame = parent_frame;
    stamp.child_frame  = child_frame;
    stamp.tx           = timed.transform.translation.x;
    stamp.ty           = timed.transform.translation.y;
    stamp.tz           = timed.transform.translation.z;
    stamp.qx           = timed.transform.rotation.x;
    stamp.qy           = timed.transform.rotation.y;
    stamp.qz           = timed.transform.rotation.z;
    stamp.qw           = timed.transform.rotation.w;
    stamp.stamp_ns     = timed.stamp_ns;
    stamp.is_static    = timed.is_static;
    return stamp;
}

TransformResult TfBuffer::to_result(const spectra::Transform& transform)
{
    TransformResult result;
    result.ok = true;
    result.tx = transform.translation.x;
    result.ty = transform.translation.y;
    result.tz = transform.translation.z;
    result.qx = transform.rotation.x;
    result.qy = transform.rotation.y;
    result.qz = transform.rotation.z;
    result.qw = transform.rotation.w;
    quat_to_euler_deg(result.qx,
                      result.qy,
                      result.qz,
                      result.qw,
                      result.roll_deg,
                      result.pitch_deg,
                      result.yaw_deg);
    return result;
}

spectra::Transform TfBuffer::stamp_to_transform(const TransformStamp& stamp)
{
    return {
        spectra::vec3{stamp.tx, stamp.ty, stamp.tz},
        spectra::quat_normalize(make_quat(stamp.qx, stamp.qy, stamp.qz, stamp.qw)),
    };
}

std::string TfBuffer::normalize_frame_id(std::string_view frame_id)
{
    if (!frame_id.empty() && frame_id.front() == '/')
        frame_id.remove_prefix(1);
    return std::string(frame_id);
}

void TfBuffer::quat_to_euler_deg(double  qx,
                                 double  qy,
                                 double  qz,
                                 double  qw,
                                 double& roll,
                                 double& pitch,
                                 double& yaw)
{
    constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;

    const double sinr_cosp = 2.0 * (qw * qx + qy * qz);
    const double cosr_cosp = 1.0 - 2.0 * (qx * qx + qy * qy);
    roll                   = std::atan2(sinr_cosp, cosr_cosp) * kRadToDeg;

    const double sinp = 2.0 * (qw * qy - qz * qx);
    pitch = std::fabs(sinp) >= 1.0 ? std::copysign(90.0, sinp) : std::asin(sinp) * kRadToDeg;

    const double siny_cosp = 2.0 * (qw * qz + qx * qy);
    const double cosy_cosp = 1.0 - 2.0 * (qy * qy + qz * qz);
    yaw                    = std::atan2(siny_cosp, cosy_cosp) * kRadToDeg;
}

}   // namespace spectra::adapters::ros2
