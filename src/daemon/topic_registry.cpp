#include "topic_registry.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace spectra::daemon
{

namespace
{
uint64_t now_ns()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}
}   // namespace

TopicRegistry::DeclareResult TopicRegistry::declare(const std::string& name,
                                                    ipc::TopicKind     kind,
                                                    const std::string& unit,
                                                    uint32_t           ring_capacity,
                                                    uint64_t           owner_client_id)
{
    std::lock_guard<std::mutex> lk(mutex_);
    return declare_locked(name, kind, unit, ring_capacity, owner_client_id);
}

TopicRegistry::EnsureResult TopicRegistry::ensure_declared(const std::string& name,
                                                           ipc::TopicKind     kind,
                                                           const std::string& unit,
                                                           uint32_t           ring_capacity,
                                                           uint64_t           owner_client_id)
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = topics_.find(name);
    if (it != topics_.end() && it->second.publisher_online
        && it->second.owner_client_id == owner_client_id && it->second.kind == kind)
    {
        return EnsureResult::AlreadyDeclared;
    }
    auto r = declare_locked(name, kind, unit, ring_capacity, owner_client_id);
    return r == DeclareResult::Conflict ? EnsureResult::Conflict : EnsureResult::Declared;
}

TopicRegistry::DeclareResult TopicRegistry::declare_locked(const std::string& name,
                                                           ipc::TopicKind     kind,
                                                           const std::string& unit,
                                                           uint32_t           ring_capacity,
                                                           uint64_t           owner_client_id)
{
    auto it = topics_.find(name);
    if (it == topics_.end())
    {
        Topic t;
        t.kind             = kind;
        t.unit             = unit;
        t.owner_client_id  = owner_client_id;
        t.publisher_online = true;
        t.ring_capacity    = ring_capacity == 0 ? 4096u : ring_capacity;
        // Promote subscriptions queued before the topic existed.
        if (auto pit = pending_subs_.find(name); pit != pending_subs_.end())
        {
            t.subs = std::move(pit->second);
            pending_subs_.erase(pit);
        }
        topics_.emplace(name, std::move(t));
        return DeclareResult::Created;
    }

    // Existing topic
    if (it->second.publisher_online && it->second.owner_client_id != owner_client_id)
    {
        return DeclareResult::Conflict;
    }

    // Reclaim or replace: keep accumulated subs, refresh metadata.
    // The retained ring is interleaved with the old kind's stride; replaying it
    // under a different stride would scramble every sample, so drop it.
    if (it->second.kind != kind)
    {
        it->second.ring.clear();
        it->second.total_samples = 0;
    }
    // A publisher that starts again may count x anew.
    if (it->second.ring.empty())
        it->second.x_before.reset();
    else if (it->second.last_x)
        it->second.x_before = it->second.last_x;
    it->second.last_x.reset();
    it->second.max_x.reset();
    it->second.x_forward        = 0.0;
    it->second.x_back           = 0.0;
    it->second.kind             = kind;
    it->second.unit             = unit;
    it->second.owner_client_id  = owner_client_id;
    it->second.publisher_online = true;
    if (ring_capacity != 0)
        it->second.ring_capacity = ring_capacity;
    return DeclareResult::ReclaimedByOwner;
}

bool TopicRegistry::publish(const std::string&              name,
                            const std::vector<double>&      samples,
                            ipc::TopicKind*                 kind_out,
                            std::vector<TopicSubscription>* subs_out,
                            uint64_t                        publish_ns,
                            std::vector<double>*            gap_out)
{
    if (gap_out)
        gap_out->clear();
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = topics_.find(name);
    if (it == topics_.end())
        return false;

    Topic&       t      = it->second;
    const size_t stride = stride_for(t.kind);
    if (samples.size() % stride != 0)
        return false;

    uint64_t now = publish_ns != 0 ? publish_ns : now_ns();

    // Hz estimator: EWMA over inter-arrival times (per call, not per sample).
    if (t.last_publish_ns != 0 && now > t.last_publish_ns)
    {
        auto dt = static_cast<double>(now - t.last_publish_ns);
        if (t.ewma_dt_ns == 0.0)
            t.ewma_dt_ns = dt;
        else
            t.ewma_dt_ns = 0.9 * t.ewma_dt_ns + 0.1 * dt;
    }
    t.last_publish_ns = std::max(t.last_publish_ns, now);

    // The first sample after a declare().
    if (t.x_before && !samples.empty())
    {
        if (samples[0] < *t.x_before)
        {
            std::vector<double> gap(stride, std::numeric_limits<double>::quiet_NaN());
            gap[0] = samples[0];
            t.ring.insert(t.ring.end(), gap.begin(), gap.end());
            if (gap_out)
                *gap_out = std::move(gap);
        }
        t.x_before.reset();
    }

    // Append to ring (bounded).
    t.ring.insert(t.ring.end(), samples.begin(), samples.end());
    size_t cap = static_cast<size_t>(t.ring_capacity) * stride;
    while (t.ring.size() > cap)
        t.ring.pop_front();

    t.total_samples += samples.size() / stride;

    for (size_t i = 0; i < samples.size(); i += stride)
    {
        const double x = samples[i];
        if (!std::isfinite(x))
            continue;
        if (t.last_x)
            (x < *t.last_x ? t.x_back : t.x_forward) += std::abs(x - *t.last_x);
        t.last_x = x;
        t.max_x  = std::max(t.max_x.value_or(x), x);
    }

    if (kind_out)
        *kind_out = t.kind;
    if (subs_out)
        *subs_out = t.subs;
    return true;
}

bool TopicRegistry::is_owner(const std::string& name, uint64_t client_id) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = topics_.find(name);
    return it != topics_.end() && it->second.owner_client_id == client_id;
}

void TopicRegistry::on_client_disconnect(uint64_t client_id)
{
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& kv : topics_)
    {
        if (kv.second.owner_client_id == client_id && kv.second.publisher_online)
            kv.second.publisher_online = false;
    }
}

bool TopicRegistry::subscribe(const std::string& name, const TopicSubscription& sub)
{
    return subscribe(name, sub, nullptr, nullptr);
}

bool TopicRegistry::subscribe(const std::string&       name,
                              const TopicSubscription& sub,
                              ipc::TopicKind*          kind_out,
                              std::vector<double>*     retained_samples_out)
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = topics_.find(name);
    if (it == topics_.end())
        return false;
    Topic& t    = it->second;
    auto&  subs = t.subs;
    if (std::find(subs.begin(), subs.end(), sub) == subs.end())
        subs.push_back(sub);
    if (kind_out)
        *kind_out = t.kind;
    if (retained_samples_out)
        retained_samples_out->assign(t.ring.begin(), t.ring.end());
    return true;
}

bool TopicRegistry::subscribe_or_defer(const std::string&       name,
                                       const TopicSubscription& sub,
                                       ipc::TopicKind*          kind_out,
                                       std::vector<double>*     retained_samples_out)
{
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (topics_.find(name) == topics_.end())
        {
            auto& pending = pending_subs_[name];
            if (std::find(pending.begin(), pending.end(), sub) == pending.end())
                pending.push_back(sub);
            return false;
        }
    }
    return subscribe(name, sub, kind_out, retained_samples_out);
}

size_t TopicRegistry::pending_count(const std::string& name) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = pending_subs_.find(name);
    return it == pending_subs_.end() ? 0 : it->second.size();
}

void TopicRegistry::unsubscribe(const TopicSubscription& sub)
{
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& kv : topics_)
    {
        auto& subs = kv.second.subs;
        subs.erase(std::remove(subs.begin(), subs.end(), sub), subs.end());
    }
    for (auto it = pending_subs_.begin(); it != pending_subs_.end();)
    {
        auto& subs = it->second;
        subs.erase(std::remove(subs.begin(), subs.end(), sub), subs.end());
        it = subs.empty() ? pending_subs_.erase(it) : std::next(it);
    }
}

void TopicRegistry::on_series_removed(uint64_t figure_id, uint32_t series_index)
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        reindex = [&](std::vector<TopicSubscription>& subs)
    {
        subs.erase(
            std::remove_if(subs.begin(),
                           subs.end(),
                           [&](const TopicSubscription& s)
                           { return s.figure_id == figure_id && s.series_index == series_index; }),
            subs.end());
        for (auto& s : subs)
        {
            if (s.figure_id == figure_id && s.series_index > series_index)
                --s.series_index;
        }
    };
    for (auto& kv : topics_)
        reindex(kv.second.subs);
    for (auto& kv : pending_subs_)
        reindex(kv.second);
}

std::vector<TopicRegistry::Info> TopicRegistry::snapshot() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<Info>           out;
    out.reserve(topics_.size());
    for (const auto& kv : topics_)
    {
        Info i;
        i.name             = kv.first;
        i.kind             = kv.second.kind;
        i.unit             = kv.second.unit;
        i.estimated_hz     = kv.second.ewma_dt_ns > 0.0 ? 1.0e9 / kv.second.ewma_dt_ns : 0.0;
        i.total_samples    = kv.second.total_samples;
        i.last_publish_ns  = kv.second.last_publish_ns;
        i.subscriber_count = static_cast<uint32_t>(kv.second.subs.size());
        i.publisher_online = kv.second.publisher_online;
        out.push_back(std::move(i));
    }
    return out;
}

bool TopicRegistry::exists(const std::string& name) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return topics_.find(name) != topics_.end();
}

std::optional<ipc::TopicKind> TopicRegistry::kind_of(const std::string& name) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = topics_.find(name);
    if (it == topics_.end())
        return std::nullopt;
    return it->second.kind;
}

std::optional<uint32_t> TopicRegistry::ring_capacity_of(const std::string& name) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = topics_.find(name);
    if (it == topics_.end())
        return std::nullopt;
    return it->second.ring_capacity;
}

bool TopicRegistry::runs_forward(const Topic& t)
{
    // Samples out of order go back a little; a path or a sweep that starts
    // again goes back about as far as it went forward.
    return t.x_back <= 0.25 * t.x_forward;
}

bool TopicRegistry::runs_forward(const std::string& name) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    auto                        it = topics_.find(name);
    return it == topics_.end() || runs_forward(it->second);
}

TopicShape TopicRegistry::shape_of(const std::string& name) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    TopicShape                  shape;
    auto                        it = topics_.find(name);
    if (it == topics_.end())
        return shape;
    const Topic& t     = it->second;
    shape.runs_forward = runs_forward(t);
    for (size_t i = 1; i < t.ring.size(); i += stride_for(t.kind))
    {
        const double y = t.ring[i];
        if (!std::isfinite(y))
            continue;
        if (!shape.y)
            shape.y = AxisLimits{y, y};
        shape.y->min = std::min(shape.y->min, y);
        shape.y->max = std::max(shape.y->max, y);
    }
    return shape;
}

std::optional<double> TopicRegistry::newest_x(
    const std::function<bool(const TopicSubscription&)>& shown) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    std::optional<double>       newest;
    for (const auto& kv : topics_)
    {
        const Topic& t = kv.second;
        if (!t.max_x || (newest && *t.max_x <= *newest))
            continue;
        if (std::any_of(t.subs.begin(), t.subs.end(), shown))
            newest = t.max_x;
    }
    return newest;
}

bool TopicRegistry::take_window_end(const TopicSubscription& sub)
{
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& kv : topics_)
    {
        auto& subs = kv.second.subs;
        auto  it   = std::find(subs.begin(), subs.end(), sub);
        if (it == subs.end())
            continue;
        if (it->live_window <= 0.0f || runs_forward(kv.second))
            return false;
        it->live_window = 0.0f;
        return true;
    }
    return false;
}

}   // namespace spectra::daemon
