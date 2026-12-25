#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "../ipc/message.hpp"
#include "topic_live_view.hpp"

namespace spectra::daemon
{

// A subscriber routes incoming topic samples to a specific (figure, axes, series).
struct TopicSubscription
{
    uint64_t figure_id    = 0;
    uint32_t axes_index   = 0;
    uint32_t series_index = 0;
    // The live window this subscription turned on (seconds; 0 = none).  Not
    // part of its identity.
    float live_window = 0.0f;

    bool operator==(const TopicSubscription& o) const noexcept
    {
        return figure_id == o.figure_id && axes_index == o.axes_index
               && series_index == o.series_index;
    }
};

// Named, type-erased data stream. Survives client disconnects: publisher may
// reconnect later and resume pushing to the same topic name.
class TopicRegistry
{
   public:
    struct Info
    {
        std::string    name;
        ipc::TopicKind kind = ipc::TopicKind::Scalar2D;
        std::string    unit;
        double         estimated_hz     = 0.0;
        uint64_t       total_samples    = 0;
        uint64_t       last_publish_ns  = 0;
        uint32_t       subscriber_count = 0;
        bool           publisher_online = false;
    };

    enum class DeclareResult
    {
        Created,
        ReclaimedByOwner,   // existing topic was offline and now reclaimed
        Conflict,           // already owned by a different live publisher
    };

    // ─── Publisher API ────────────────────────────────────────────────────

    DeclareResult declare(const std::string& name,
                          ipc::TopicKind     kind,
                          const std::string& unit,
                          uint32_t           ring_capacity,
                          uint64_t           owner_client_id);

    // Push samples. Returns subscribers to fan out to (copied under the lock).
    // 'samples' uses the same interleaved layout as the IPC payload (2 doubles
    // per Scalar2D sample, 3 doubles per Scalar3D sample). 'kind_out' yields
    // the topic kind so the caller can convert to the figure store float layout.
    // Returns false if the topic is unknown, or if samples.size() is not a
    // multiple of the topic's stride (the samples are then dropped so the
    // interleaved ring never becomes misaligned).
    // 'publish_ns' is the steady_clock arrival time used by the Hz estimator;
    // 0 means now.  Callers that publish from a queue pass the time the
    // message arrived so draining a backlog does not read as a rate spike.
    // 'gap_out' receives the sample to put before 'samples' when a publisher
    // that declared the topic anew starts behind the last sample of the one
    // before: its y is NaN, so lines do not join the two.  Empty otherwise.
    bool publish(const std::string&              name,
                 const std::vector<double>&      samples,
                 ipc::TopicKind*                 kind_out,
                 std::vector<TopicSubscription>* subs_out,
                 uint64_t                        publish_ns = 0,
                 std::vector<double>*            gap_out    = nullptr);

    // Whether 'client_id' is the publisher that declared the topic: nobody
    // else may publish to it.
    bool is_owner(const std::string& name, uint64_t client_id) const;

    enum class EnsureResult
    {
        AlreadyDeclared,   // owner already holds the topic online; nothing changed
        Declared,          // created, or reclaimed while offline (topic list changed)
        Conflict,          // owned by a different live publisher
    };

    // Declare-on-first-sight for in-process producers (bridges, plugin data
    // sources): a no-op when `owner_client_id` already owns `name` online with
    // the same kind, otherwise behaves like declare().
    EnsureResult ensure_declared(const std::string& name,
                                 ipc::TopicKind     kind,
                                 const std::string& unit,
                                 uint32_t           ring_capacity,
                                 uint64_t           owner_client_id);

    // Forget all topics owned by this client (mark offline). Pending
    // subscribers remain so the topic re-attaches on next declare().
    void on_client_disconnect(uint64_t client_id);

    // ─── Subscriber API ───────────────────────────────────────────────────

    bool subscribe(const std::string& name, const TopicSubscription& sub);
    bool subscribe(const std::string&       name,
                   const TopicSubscription& sub,
                   ipc::TopicKind*          kind_out,
                   std::vector<double>*     retained_samples_out);
    // Subscribe now if the topic exists; otherwise queue a pending
    // subscription that is promoted when the topic is first declared (used
    // when a layout is opened before its publishers start).  Returns true if
    // subscribed now (kind / retained samples are then filled in as for
    // subscribe()), false if queued.
    bool subscribe_or_defer(const std::string&       name,
                            const TopicSubscription& sub,
                            ipc::TopicKind*          kind_out,
                            std::vector<double>*     retained_samples_out);
    // Pending (not yet promoted) subscriptions for a topic name.
    size_t pending_count(const std::string& name) const;

    // Drops the subscription, whether active or pending.
    void unsubscribe(const TopicSubscription& sub);

    // A series was erased from a figure, so every later series index in that
    // figure shifted down by one. Drops subscriptions that targeted the removed
    // series and re-indexes the ones that pointed past it.
    void on_series_removed(uint64_t figure_id, uint32_t series_index);

    // ─── Discovery ────────────────────────────────────────────────────────

    std::vector<Info> snapshot() const;

    bool                          exists(const std::string& name) const;
    std::optional<ipc::TopicKind> kind_of(const std::string& name) const;
    std::optional<uint32_t>       ring_capacity_of(const std::string& name) const;

    // ─── Live time window ─────────────────────────────────────────────────

    // Whether the topic's x runs forward, as time does: true until its samples
    // go back a good part of the way they went forward (an XY path, a sweep
    // sent again and again).  A few samples out of order do not count, and a
    // publisher that declares the topic anew starts over.
    bool runs_forward(const std::string& name) const;

    // runs_forward() and the y range of the retained samples.
    TopicShape shape_of(const std::string& name) const;

    // The newest x published by the topics with a subscription that @p shown
    // accepts, each since its publisher last declared it.  Nothing before the
    // first sample.  Axes that share x share a right edge: ask for all of them.
    // @p shown is called with the registry locked.
    std::optional<double> newest_x(
        const std::function<bool(const TopicSubscription&)>& shown) const;

    // True once for a subscription that turned on a live window
    // (TopicSubscription::live_window) when its topic no longer runs forward:
    // the window does not suit it.
    bool take_window_end(const TopicSubscription& sub);

    // Number of doubles per sample for a topic kind (2 for Scalar2D, 3 for Scalar3D).
    static size_t stride_for(ipc::TopicKind kind)
    {
        return kind == ipc::TopicKind::Scalar3D ? 3u : 2u;
    }

   private:
    DeclareResult declare_locked(const std::string& name,
                                 ipc::TopicKind     kind,
                                 const std::string& unit,
                                 uint32_t           ring_capacity,
                                 uint64_t           owner_client_id);

    struct Topic
    {
        ipc::TopicKind kind = ipc::TopicKind::Scalar2D;
        std::string    unit;
        uint64_t       owner_client_id  = 0;
        bool           publisher_online = false;
        uint32_t       ring_capacity    = 4096;
        // Last N samples (interleaved doubles). Used to prime late subscribers
        // immediately when a topic is dragged onto a plot.
        std::deque<double> ring;
        uint64_t           total_samples   = 0;
        uint64_t           last_publish_ns = 0;
        double             ewma_dt_ns      = 0.0;
        // How x moved since the last declare(): see runs_forward().
        std::optional<double> last_x;
        std::optional<double> max_x;
        double                x_forward = 0.0;
        double                x_back    = 0.0;
        // The last x before the declare(), until a sample follows it.
        std::optional<double>          x_before;
        std::vector<TopicSubscription> subs;
    };

    static bool runs_forward(const Topic& t);

    mutable std::mutex                     mutex_;
    std::unordered_map<std::string, Topic> topics_;
    // Subscriptions queued for topics not declared yet (see subscribe_or_defer).
    std::unordered_map<std::string, std::vector<TopicSubscription>> pending_subs_;
};

}   // namespace spectra::daemon
