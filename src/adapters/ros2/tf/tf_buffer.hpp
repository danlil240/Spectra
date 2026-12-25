#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string_view>
#include <string>
#include <unordered_map>
#include <vector>

#include <spectra/math3d.hpp>

namespace spectra::adapters::ros2
{

struct TransformStamp
{
    std::string parent_frame;
    std::string child_frame;

    double tx{0.0};
    double ty{0.0};
    double tz{0.0};

    double qx{0.0};
    double qy{0.0};
    double qz{0.0};
    double qw{1.0};

    uint64_t stamp_ns{0};   // message header time; used for lookups and interpolation
    uint64_t recv_ns{0};    // receive time, see set_playback_time_ns(); 0 = set on injection
    bool     is_static{false};
};

struct TfFrameStats
{
    std::string          frame_id;
    std::string          parent_frame_id;
    bool                 is_static{false};
    TransformStamp       last_transform;
    std::deque<uint64_t> recv_timestamps_ns;
    double               hz{0.0};
    uint64_t             age_ms{0};
    bool                 stale{false};
    bool                 ever_received{false};
    // Why the newest sample was not taken, e.g. "invalid transform (NaN) from odom"; empty
    // when it was.
    std::string refused;

    void push(uint64_t now_ns,
              uint64_t stale_threshold_ms,
              uint64_t hz_window_ns = 1'000'000'000ULL);
    void compute(uint64_t now_ns,
                 uint64_t stale_threshold_ms,
                 uint64_t hz_window_ns = 1'000'000'000ULL);
};

struct TfTreeSnapshot
{
    std::vector<TfFrameStats>                                 frames;
    std::vector<std::string>                                  roots;
    std::unordered_map<std::string, std::vector<std::string>> children;
    uint64_t                                                  snapshot_ns{0};
    uint32_t                                                  total_frames{0};
    // Of the frames that have a parent; a root has no transform of its own.
    uint32_t static_frames{0};
    uint32_t dynamic_frames{0};
    uint32_t stale_frames{0};
    // Frames that are above themselves, one list per loop, from parent to child.  No root
    // leads to them.
    std::vector<std::vector<std::string>> loops;
};

struct TransformResult
{
    bool        ok{false};
    double      tx{0.0};
    double      ty{0.0};
    double      tz{0.0};
    double      qx{0.0};
    double      qy{0.0};
    double      qz{0.0};
    double      qw{1.0};
    std::string error;
    double      roll_deg{0.0};
    double      pitch_deg{0.0};
    double      yaw_deg{0.0};
};

// Answer of TfBuffer::lookup_nearest().
struct NearestTransform
{
    bool               ok{false};
    spectra::Transform transform{};
    // How far the farthest sample used is from the requested time; 0 when every
    // edge could be interpolated at that time.
    uint64_t time_error_ns{0};
    // Some edge has no sample as new as the requested time yet: asking again
    // after more transforms have arrived can give a better answer.
    bool        can_improve{false};
    std::string error;
};

class TfBuffer
{
   public:
    // A sample this much older than the newest one of its frame is not late: time went
    // back (a looped bag, a restarted simulation).
    static constexpr uint64_t kTimeJumpNs = 2'000'000'000;

    TfBuffer() = default;

    // When time goes back, the frame's history starts over with this sample.  One that is no
    // transform (NaN, a rotation of zeros) is refused, see TfFrameStats::refused.
    void inject_transform(const TransformStamp& ts);
    void clear();
    // Clear, but keep what /tf_static gave.
    void clear_dynamic();

    // What "now" is for the rates and ages of the frames while a bag is played: the time of
    // the playhead.  0, the default: the steady clock.
    void set_playback_time_ns(uint64_t now_ns);

    void     set_stale_threshold_ms(uint64_t ms);
    uint64_t stale_threshold_ms() const;

    void     set_hz_window_ms(uint64_t ms);
    uint64_t hz_window_ms() const;

    void   set_cache_duration_s(double seconds);
    double cache_duration_s() const;

    size_t frame_count() const;
    // Stored receive timestamps for one frame (bounded by the Hz window).
    size_t   recv_timestamp_count(const std::string& frame_id) const;
    uint64_t tree_rebuild_count() const;
    // Grows with every transform received.
    uint64_t update_count() const;
    // The root with the most frames below it, the first by name of several; empty
    // without frames.
    std::string main_root() const;
    bool        has_frame(const std::string& frame_id) const;

    TfTreeSnapshot  snapshot() const;
    TransformResult lookup_transform(const std::string& source_frame,
                                     const std::string& target_frame,
                                     uint64_t           lookup_time_ns = 0) const;
    // Like lookup_transform(), but an edge without a sample around the requested
    // time contributes its sample nearest to it instead of failing.
    NearestTransform         lookup_nearest(const std::string& source_frame,
                                            const std::string& target_frame,
                                            uint64_t           lookup_time_ns) const;
    bool                     can_transform(const std::string& source_frame,
                                           const std::string& target_frame,
                                           uint64_t           lookup_time_ns = 0) const;
    std::vector<std::string> all_frames() const;

   private:
    struct TimedTransform
    {
        uint64_t           stamp_ns{0};
        spectra::Transform transform;
        bool               is_static{false};
    };

    uint64_t                 now_unlocked() const;
    void                     rebuild_tree_unlocked();
    void                     prune_history_unlocked(const std::string& child_frame);
    std::vector<std::string> chain_to_root_unlocked(const std::string& frame) const;
    // Composes the edges between two known, different frames.  sample(child)
    // returns the transform of one edge, or nullopt to fail the lookup.
    template <typename Sample>
    bool                          compose_chain_unlocked(const std::string&  source,
                                                         const std::string&  target,
                                                         const Sample&       sample,
                                                         spectra::Transform& out,
                                                         std::string&        error) const;
    std::optional<TimedTransform> sample_edge_unlocked(const std::string& child_frame,
                                                       uint64_t           lookup_time_ns) const;

    static TransformStamp     timed_to_stamp(const std::string&    parent_frame,
                                             const std::string&    child_frame,
                                             const TimedTransform& timed);
    static TransformResult    to_result(const spectra::Transform& transform);
    static spectra::Transform stamp_to_transform(const TransformStamp& stamp);
    static std::string        normalize_frame_id(std::string_view frame_id);
    static void               quat_to_euler_deg(double  qx,
                                                double  qy,
                                                double  qz,
                                                double  qw,
                                                double& roll,
                                                double& pitch,
                                                double& yaw);

    mutable std::mutex                                          mutex_;
    std::unordered_map<std::string, TfFrameStats>               frames_;
    std::unordered_map<std::string, std::string>                parent_of_;
    std::unordered_map<std::string, std::vector<std::string>>   children_of_;
    std::unordered_map<std::string, std::deque<TimedTransform>> history_by_child_;
    uint64_t                                                    stale_threshold_ms_{500};
    uint64_t                                                    hz_window_ms_{1000};
    uint64_t                                                    playback_ns_{0};
    uint64_t cache_duration_ns_{10'000'000'000ULL};
    uint64_t tree_rebuild_count_{0};
    uint64_t update_count_{0};
};

}   // namespace spectra::adapters::ros2
