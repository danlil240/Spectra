#include "ui/animation/timeline_editor.hpp"
#include "core/json_key.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <sstream>

#include "ui/animation/camera_animator.hpp"
#include "ui/animation/keyframe_interpolator.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "imgui.h"

    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
#endif

namespace spectra
{

TimelineEditor::TimelineEditor() : view_end_(duration_) {}

// ─── Playback ────────────────────────────────────────────────────────────────

void TimelineEditor::play()
{
    std::lock_guard lock(mutex_);
    if (state_ == PlaybackState::Stopped)
    {
        playhead_      = 0.0f;
        ping_pong_dir_ = 1;
    }
    state_ = PlaybackState::Playing;
    fire_playback_change();
}

void TimelineEditor::pause()
{
    std::lock_guard lock(mutex_);
    if (state_ == PlaybackState::Playing || state_ == PlaybackState::Recording)
    {
        state_ = PlaybackState::Paused;
        fire_playback_change();
    }
}

void TimelineEditor::stop()
{
    std::lock_guard lock(mutex_);
    state_         = PlaybackState::Stopped;
    playhead_      = 0.0f;
    ping_pong_dir_ = 1;
    fire_playback_change();
}

void TimelineEditor::toggle_play()
{
    std::lock_guard lock(mutex_);
    if (state_ == PlaybackState::Playing)
    {
        state_ = PlaybackState::Paused;
    }
    else
    {
        if (state_ == PlaybackState::Stopped)
        {
            playhead_      = 0.0f;
            ping_pong_dir_ = 1;
        }
        state_ = PlaybackState::Playing;
    }
    fire_playback_change();
}

PlaybackState TimelineEditor::playback_state() const
{
    std::lock_guard lock(mutex_);
    return state_;
}

bool TimelineEditor::is_playing() const
{
    std::lock_guard lock(mutex_);
    return state_ == PlaybackState::Playing;
}

bool TimelineEditor::is_recording() const
{
    std::lock_guard lock(mutex_);
    return state_ == PlaybackState::Recording;
}

// ─── Playhead ────────────────────────────────────────────────────────────────

float TimelineEditor::playhead() const
{
    std::lock_guard lock(mutex_);
    return playhead_;
}

void TimelineEditor::set_playhead(float time)
{
    std::lock_guard lock(mutex_);
    playhead_ = time;
    clamp_playhead();
}

bool TimelineEditor::advance(float dt)
{
    std::lock_guard lock(mutex_);
    if (state_ != PlaybackState::Playing && state_ != PlaybackState::Recording)
    {
        return false;
    }

    float       loop_end   = effective_loop_out();
    float       loop_start = has_loop_region_ ? loop_in_ : 0.0f;
    const float scaled_dt  = dt * playback_speed_;

    auto eval_all = [&]()
    {
        if (interpolator_)
            interpolator_->evaluate(playhead_);
        if (camera_animator_)
            camera_animator_->evaluate_at(playhead_);
    };

    if (loop_mode_ == LoopMode::PingPong)
    {
        playhead_ += scaled_dt * static_cast<float>(ping_pong_dir_);

        if (playhead_ >= loop_end)
        {
            playhead_      = loop_end - (playhead_ - loop_end);
            ping_pong_dir_ = -1;
        }
        else if (playhead_ <= loop_start)
        {
            playhead_      = loop_start + (loop_start - playhead_);
            ping_pong_dir_ = 1;
        }
        clamp_playhead();
        eval_all();
        return true;
    }

    playhead_ += scaled_dt;

    if (playhead_ >= loop_end)
    {
        if (loop_mode_ == LoopMode::Loop)
        {
            float overshoot = playhead_ - loop_end;
            float span      = loop_end - loop_start;
            playhead_ = (span > 1e-6f) ? (loop_start + std::fmod(overshoot, span)) : loop_start;
            clamp_playhead();
            eval_all();
            return true;
        }
        // LoopMode::None — stop at end
        playhead_ = loop_end;
        eval_all();
        state_ = PlaybackState::Stopped;
        fire_playback_change();
        return false;
    }

    eval_all();
    return true;
}

void TimelineEditor::scrub_to(float time)
{
    std::lock_guard lock(mutex_);
    playhead_ = time;
    clamp_playhead();
    if (interpolator_)
        interpolator_->evaluate(playhead_);
    if (camera_animator_)
        camera_animator_->evaluate_at(playhead_);
    if (on_scrub_)
    {
        on_scrub_(playhead_);
    }
}

void TimelineEditor::step_forward()
{
    std::lock_guard lock(mutex_);
    if (fps_ <= 0.0f)
        return;
    float frame_dur = 1.0f / fps_;
    playhead_ += frame_dur;
    clamp_playhead();
    if (interpolator_)
        interpolator_->evaluate(playhead_);
    if (camera_animator_)
        camera_animator_->evaluate_at(playhead_);
}

void TimelineEditor::step_backward()
{
    std::lock_guard lock(mutex_);
    if (fps_ <= 0.0f)
        return;
    float frame_dur = 1.0f / fps_;
    playhead_ -= frame_dur;
    clamp_playhead();
    if (interpolator_)
        interpolator_->evaluate(playhead_);
    if (camera_animator_)
        camera_animator_->evaluate_at(playhead_);
}

float TimelineEditor::playback_speed() const
{
    std::lock_guard lock(mutex_);
    return playback_speed_;
}

void TimelineEditor::set_playback_speed(float speed)
{
    std::lock_guard lock(mutex_);
    playback_speed_ = std::clamp(speed, 0.1f, 8.0f);
}

// ─── Duration & FPS ──────────────────────────────────────────────────────────

float TimelineEditor::duration() const
{
    std::lock_guard lock(mutex_);
    return duration_;
}

void TimelineEditor::set_duration(float seconds)
{
    std::lock_guard lock(mutex_);
    duration_ = std::max(0.0f, seconds);
    if (!has_loop_region_)
    {
        view_end_ = duration_;
    }
    clamp_playhead();
}

float TimelineEditor::fps() const
{
    std::lock_guard lock(mutex_);
    return fps_;
}

void TimelineEditor::set_fps(float target_fps)
{
    std::lock_guard lock(mutex_);
    fps_ = std::max(1.0f, target_fps);
}

uint32_t TimelineEditor::frame_count() const
{
    std::lock_guard lock(mutex_);
    return static_cast<uint32_t>(std::ceil(duration_ * fps_));
}

uint32_t TimelineEditor::current_frame() const
{
    std::lock_guard lock(mutex_);
    return static_cast<uint32_t>(std::floor(playhead_ * fps_));
}

float TimelineEditor::frame_to_time(uint32_t frame) const
{
    std::lock_guard lock(mutex_);
    if (fps_ <= 0.0f)
        return 0.0f;
    return static_cast<float>(frame) / fps_;
}

uint32_t TimelineEditor::time_to_frame(float time) const
{
    std::lock_guard lock(mutex_);
    return static_cast<uint32_t>(std::floor(time * fps_));
}

// ─── Loop ────────────────────────────────────────────────────────────────────

LoopMode TimelineEditor::loop_mode() const
{
    std::lock_guard lock(mutex_);
    return loop_mode_;
}

void TimelineEditor::set_loop_mode(LoopMode mode)
{
    std::lock_guard lock(mutex_);
    loop_mode_ = mode;
    if (mode != LoopMode::PingPong)
    {
        ping_pong_dir_ = 1;
    }
}

float TimelineEditor::loop_in() const
{
    std::lock_guard lock(mutex_);
    return has_loop_region_ ? loop_in_ : 0.0f;
}

float TimelineEditor::loop_out() const
{
    std::lock_guard lock(mutex_);
    return effective_loop_out();
}

void TimelineEditor::set_loop_region(float in, float out)
{
    std::lock_guard lock(mutex_);
    loop_in_  = std::max(0.0f, in);
    loop_out_ = std::min(out, duration_);
    if (loop_out_ <= loop_in_)
    {
        loop_out_ = loop_in_ + 0.001f;
    }
    has_loop_region_ = true;
}

void TimelineEditor::clear_loop_region()
{
    std::lock_guard lock(mutex_);
    has_loop_region_ = false;
    loop_in_         = 0.0f;
    loop_out_        = 0.0f;
}

// ─── Snap ────────────────────────────────────────────────────────────────────

SnapMode TimelineEditor::snap_mode() const
{
    std::lock_guard lock(mutex_);
    return snap_mode_;
}

void TimelineEditor::set_snap_mode(SnapMode mode)
{
    std::lock_guard lock(mutex_);
    snap_mode_ = mode;
}

float TimelineEditor::snap_interval() const
{
    std::lock_guard lock(mutex_);
    return snap_interval_;
}

void TimelineEditor::set_snap_interval(float interval)
{
    std::lock_guard lock(mutex_);
    snap_interval_ = std::max(0.001f, interval);
}

float TimelineEditor::snap_time(float time) const
{
    std::lock_guard lock(mutex_);
    switch (snap_mode_)
    {
        case SnapMode::Frame:
        {
            if (fps_ <= 0.0f)
                return time;
            float frame_dur = 1.0f / fps_;
            return std::round(time / frame_dur) * frame_dur;
        }
        case SnapMode::Beat:
        {
            if (snap_interval_ <= 0.0f)
                return time;
            return std::round(time / snap_interval_) * snap_interval_;
        }
        case SnapMode::None:
        default:
            return time;
    }
}

// ─── Tracks ──────────────────────────────────────────────────────────────────

uint32_t TimelineEditor::add_track(const std::string& name, Color color)
{
    std::lock_guard lock(mutex_);
    uint32_t        id = next_track_id_++;
    TimelineTrack   track;
    track.id    = id;
    track.name  = name;
    track.color = color;
    tracks_.push_back(std::move(track));
    return id;
}

void TimelineEditor::remove_track(uint32_t track_id)
{
    std::lock_guard lock(mutex_);
    std::erase_if(tracks_, [track_id](const TimelineTrack& t) { return t.id == track_id; });
}

void TimelineEditor::rename_track(uint32_t track_id, const std::string& name)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            t.name = name;
            return;
        }
    }
}

TimelineTrack* TimelineEditor::get_track(uint32_t track_id)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
            return &t;
    }
    return nullptr;
}

const TimelineTrack* TimelineEditor::get_track(uint32_t track_id) const
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
            return &t;
    }
    return nullptr;
}

const std::vector<TimelineTrack>& TimelineEditor::tracks() const
{
    std::lock_guard lock(mutex_);
    return tracks_;
}

size_t TimelineEditor::track_count() const
{
    std::lock_guard lock(mutex_);
    return tracks_.size();
}

void TimelineEditor::set_track_visible(uint32_t track_id, bool visible)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            t.visible = visible;
            return;
        }
    }
}

void TimelineEditor::set_track_locked(uint32_t track_id, bool locked)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            t.locked = locked;
            return;
        }
    }
}

// ─── Keyframes ───────────────────────────────────────────────────────────────

void TimelineEditor::add_keyframe(uint32_t track_id, float time)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            if (t.locked)
                return;

            // Check for duplicate (within tolerance)
            for (const auto& kf : t.keyframes)
            {
                if (std::abs(kf.time - time) < 0.001f)
                    return;
            }

            KeyframeMarker kf;
            kf.time     = time;
            kf.track_id = track_id;
            t.keyframes.push_back(kf);

            // Keep sorted
            std::sort(t.keyframes.begin(),
                      t.keyframes.end(),
                      [](const KeyframeMarker& a, const KeyframeMarker& b)
                      { return a.time < b.time; });

            if (on_keyframe_added_)
            {
                on_keyframe_added_(track_id, time);
            }
            return;
        }
    }
}

void TimelineEditor::remove_keyframe(uint32_t track_id, float time)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            if (t.locked)
                return;

            auto it = std::find_if(t.keyframes.begin(),
                                   t.keyframes.end(),
                                   [time](const KeyframeMarker& kf)
                                   { return std::abs(kf.time - time) < 0.001f; });
            if (it != t.keyframes.end())
            {
                t.keyframes.erase(it);
                if (on_keyframe_removed_)
                {
                    on_keyframe_removed_(track_id, time);
                }
            }
            return;
        }
    }
}

void TimelineEditor::move_keyframe(uint32_t track_id, float old_time, float new_time)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            if (t.locked)
                return;

            auto it = std::find_if(t.keyframes.begin(),
                                   t.keyframes.end(),
                                   [old_time](const KeyframeMarker& kf)
                                   { return std::abs(kf.time - old_time) < 0.001f; });
            if (it != t.keyframes.end())
            {
                it->time = std::clamp(new_time, 0.0f, duration_);
                std::sort(t.keyframes.begin(),
                          t.keyframes.end(),
                          [](const KeyframeMarker& a, const KeyframeMarker& b)
                          { return a.time < b.time; });
            }
            return;
        }
    }
}

void TimelineEditor::clear_keyframes(uint32_t track_id)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            t.keyframes.clear();
            return;
        }
    }
}

size_t TimelineEditor::total_keyframe_count() const
{
    std::lock_guard lock(mutex_);
    size_t          count = 0;
    for (const auto& t : tracks_)
    {
        count += t.keyframes.size();
    }
    return count;
}

// ─── Selection ───────────────────────────────────────────────────────────────

void TimelineEditor::select_keyframe(uint32_t track_id, float time)
{
    std::lock_guard lock(mutex_);
    auto*           kf = find_keyframe(track_id, time);
    if (kf)
    {
        kf->selected = true;
        fire_selection_change();
    }
}

void TimelineEditor::deselect_keyframe(uint32_t track_id, float time)
{
    std::lock_guard lock(mutex_);
    auto*           kf = find_keyframe(track_id, time);
    if (kf)
    {
        kf->selected = false;
        fire_selection_change();
    }
}

void TimelineEditor::select_all_keyframes()
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        for (auto& kf : t.keyframes)
        {
            kf.selected = true;
        }
    }
    fire_selection_change();
}

void TimelineEditor::deselect_all()
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        for (auto& kf : t.keyframes)
        {
            kf.selected = false;
        }
    }
    fire_selection_change();
}

void TimelineEditor::select_keyframes_in_range(float t_min, float t_max)
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        for (auto& kf : t.keyframes)
        {
            if (kf.time >= t_min && kf.time <= t_max)
            {
                kf.selected = true;
            }
        }
    }
    fire_selection_change();
}

std::vector<KeyframeMarker*> TimelineEditor::selected_keyframes()
{
    std::lock_guard              lock(mutex_);
    std::vector<KeyframeMarker*> result;
    for (auto& t : tracks_)
    {
        for (auto& kf : t.keyframes)
        {
            if (kf.selected)
            {
                result.push_back(&kf);
            }
        }
    }
    return result;
}

size_t TimelineEditor::selected_count() const
{
    std::lock_guard lock(mutex_);
    size_t          count = 0;
    for (const auto& t : tracks_)
    {
        for (const auto& kf : t.keyframes)
        {
            if (kf.selected)
                ++count;
        }
    }
    return count;
}

void TimelineEditor::delete_selected()
{
    std::lock_guard lock(mutex_);
    for (auto& t : tracks_)
    {
        if (t.locked)
            continue;
        std::erase_if(t.keyframes, [](const KeyframeMarker& kf) { return kf.selected; });
    }
    fire_selection_change();
}

// ─── Zoom & Scroll ───────────────────────────────────────────────────────────

float TimelineEditor::view_start() const
{
    std::lock_guard lock(mutex_);
    return view_start_;
}

float TimelineEditor::view_end() const
{
    std::lock_guard lock(mutex_);
    return view_end_;
}

void TimelineEditor::set_view_range(float start, float end)
{
    std::lock_guard lock(mutex_);
    view_start_ = std::max(0.0f, start);
    view_end_   = std::max(view_start_ + 0.01f, end);
}

float TimelineEditor::zoom() const
{
    std::lock_guard lock(mutex_);
    return zoom_;
}

void TimelineEditor::set_zoom(float pixels_per_second)
{
    std::lock_guard lock(mutex_);
    zoom_ = std::clamp(pixels_per_second, 10.0f, 10000.0f);
}

void TimelineEditor::zoom_in()
{
    std::lock_guard lock(mutex_);
    zoom_ = std::min(zoom_ * 1.25f, 10000.0f);
    // Narrow view range around playhead
    float center     = playhead_;
    float half_range = (view_end_ - view_start_) * 0.5f / 1.25f;
    view_start_      = std::max(0.0f, center - half_range);
    view_end_        = center + half_range;
}

void TimelineEditor::zoom_out()
{
    std::lock_guard lock(mutex_);
    zoom_            = std::max(zoom_ / 1.25f, 10.0f);
    float center     = (view_start_ + view_end_) * 0.5f;
    float half_range = (view_end_ - view_start_) * 0.5f * 1.25f;
    view_start_      = std::max(0.0f, center - half_range);
    view_end_        = center + half_range;
}

void TimelineEditor::scroll_to_playhead()
{
    std::lock_guard lock(mutex_);
    float           range = view_end_ - view_start_;
    view_start_           = std::max(0.0f, playhead_ - range * 0.5f);
    view_end_             = view_start_ + range;
}

// ─── Callbacks ───────────────────────────────────────────────────────────────

void TimelineEditor::set_on_playback_change(PlaybackCallback cb)
{
    std::lock_guard lock(mutex_);
    on_playback_change_ = std::move(cb);
}

void TimelineEditor::set_on_scrub(ScrubCallback cb)
{
    std::lock_guard lock(mutex_);
    on_scrub_ = std::move(cb);
}

void TimelineEditor::set_on_keyframe_added(KeyframeCallback cb)
{
    std::lock_guard lock(mutex_);
    on_keyframe_added_ = std::move(cb);
}

void TimelineEditor::set_on_keyframe_removed(KeyframeCallback cb)
{
    std::lock_guard lock(mutex_);
    on_keyframe_removed_ = std::move(cb);
}

void TimelineEditor::set_on_selection_change(SelectionCallback cb)
{
    std::lock_guard lock(mutex_);
    on_selection_change_ = std::move(cb);
}

// ─── Internal helpers ────────────────────────────────────────────────────────

float TimelineEditor::effective_loop_out() const
{
    // Caller must hold mutex_
    if (has_loop_region_ && loop_out_ > loop_in_)
    {
        return loop_out_;
    }
    return duration_;
}

void TimelineEditor::clamp_playhead()
{
    // Caller must hold mutex_
    playhead_ = std::clamp(playhead_, 0.0f, duration_);
}

void TimelineEditor::fire_playback_change()
{
    // Caller must hold mutex_
    if (on_playback_change_)
    {
        on_playback_change_(state_);
    }
}

void TimelineEditor::fire_selection_change()
{
    // Caller must hold mutex_
    if (on_selection_change_)
    {
        std::vector<KeyframeMarker*> sel;
        for (auto& t : tracks_)
        {
            for (auto& kf : t.keyframes)
            {
                if (kf.selected)
                    sel.push_back(&kf);
            }
        }
        on_selection_change_(sel);
    }
}

KeyframeMarker* TimelineEditor::find_keyframe(uint32_t track_id, float time, float tolerance)
{
    // Caller must hold mutex_
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            for (auto& kf : t.keyframes)
            {
                if (std::abs(kf.time - time) < tolerance)
                {
                    return &kf;
                }
            }
            return nullptr;
        }
    }
    return nullptr;
}

// ─── KeyframeInterpolator integration ───────────────────────────────────────

void TimelineEditor::set_interpolator(KeyframeInterpolator* interp)
{
    std::lock_guard lock(mutex_);
    interpolator_ = interp;
}

KeyframeInterpolator* TimelineEditor::interpolator() const
{
    std::lock_guard lock(mutex_);
    return interpolator_;
}

void TimelineEditor::set_camera_animator(CameraAnimator* anim)
{
    std::lock_guard lock(mutex_);
    camera_animator_ = anim;
}

CameraAnimator* TimelineEditor::camera_animator() const
{
    std::lock_guard lock(mutex_);
    return camera_animator_;
}

void TimelineEditor::evaluate_at_playhead()
{
    std::lock_guard lock(mutex_);
    if (interpolator_)
    {
        interpolator_->evaluate(playhead_);
    }
    if (camera_animator_)
    {
        camera_animator_->evaluate_at(playhead_);
    }
}

uint32_t TimelineEditor::add_animated_track(const std::string& name,
                                            float              default_value,
                                            Color              color)
{
    std::lock_guard lock(mutex_);

    // Add the visual track and store the returned interpolator channel ID directly
    // so track_id and channel_id never silently misalign.
    uint32_t      id = next_track_id_++;
    TimelineTrack track;
    track.id    = id;
    track.name  = name;
    track.color = color;
    if (interpolator_)
    {
        track.channel_id = interpolator_->add_channel(name, default_value);
    }
    tracks_.push_back(std::move(track));

    return id;
}

void TimelineEditor::add_animated_keyframe(uint32_t track_id,
                                           float    time,
                                           float    value,
                                           int      interp_mode)
{
    std::lock_guard lock(mutex_);

    uint32_t channel_id = track_id;
    // Add visual keyframe marker to the track
    for (auto& t : tracks_)
    {
        if (t.id == track_id)
        {
            if (t.locked)
                return;
            if (t.channel_id != 0)
                channel_id = t.channel_id;

            // Check for duplicate
            for (const auto& kf : t.keyframes)
            {
                if (std::abs(kf.time - time) < 0.001f)
                {
                    // Update existing — just update the interpolator channel
                    if (interpolator_)
                    {
                        TypedKeyframe tkf(time, value, static_cast<InterpMode>(interp_mode));
                        interpolator_->add_keyframe(channel_id, tkf);
                    }
                    return;
                }
            }

            KeyframeMarker kf;
            kf.time     = time;
            kf.track_id = track_id;
            t.keyframes.push_back(kf);

            std::sort(t.keyframes.begin(),
                      t.keyframes.end(),
                      [](const KeyframeMarker& a, const KeyframeMarker& b)
                      { return a.time < b.time; });

            if (on_keyframe_added_)
            {
                on_keyframe_added_(track_id, time);
            }
            break;
        }
    }

    // Add typed keyframe to the interpolator channel
    if (interpolator_)
    {
        TypedKeyframe tkf(time, value, static_cast<InterpMode>(interp_mode));
        interpolator_->add_keyframe(channel_id, tkf);
    }
}

std::string TimelineEditor::serialize() const
{
    std::lock_guard    lock(mutex_);
    std::ostringstream ss;
    ss << "{\"duration\":" << duration_ << ",\"fps\":" << fps_
       << ",\"playback_speed\":" << playback_speed_
       << ",\"loop_mode\":" << static_cast<int>(loop_mode_)
       << ",\"snap_mode\":" << static_cast<int>(snap_mode_)
       << ",\"snap_interval\":" << snap_interval_;

    if (has_loop_region_)
    {
        ss << ",\"loop_in\":" << loop_in_ << ",\"loop_out\":" << loop_out_;
    }

    // Serialize tracks
    ss << ",\"tracks\":[";
    for (size_t i = 0; i < tracks_.size(); ++i)
    {
        if (i > 0)
            ss << ",";
        const auto& t = tracks_[i];
        ss << "{\"id\":" << t.id << ",\"channel_id\":" << t.channel_id << R"(,"name":")" << t.name
           << "\"" << ",\"color\":[" << t.color.r << "," << t.color.g << "," << t.color.b << ","
           << t.color.a << "]" << ",\"visible\":" << (t.visible ? "true" : "false")
           << ",\"locked\":" << (t.locked ? "true" : "false") << ",\"keyframes\":[";
        for (size_t k = 0; k < t.keyframes.size(); ++k)
        {
            if (k > 0)
                ss << ",";
            ss << "{\"t\":" << t.keyframes[k].time << "}";
        }
        ss << "]}";
    }
    ss << "]";

    // Include interpolator data if present
    if (interpolator_)
    {
        ss << ",\"interpolator\":" << interpolator_->serialize();
    }

    ss << "}";
    return ss.str();
}

bool TimelineEditor::deserialize(const std::string& json)
{
    std::lock_guard lock(mutex_);

    auto extract_float_in = [](const std::string& s, const std::string& key, float def) -> float
    {
        auto pos = json_find_key(s, key);
        if (pos == std::string::npos)
            return def;
        auto colon = s.find(':', pos + key.size() + 2);
        if (colon == std::string::npos)
            return def;
        try
        {
            return std::stof(s.substr(colon + 1));
        }
        catch (...)
        {
            return def;
        }
    };

    auto extract_int_in = [](const std::string& s, const std::string& key, int def) -> int
    {
        auto pos = json_find_key(s, key);
        if (pos == std::string::npos)
            return def;
        auto colon = s.find(':', pos + key.size() + 2);
        if (colon == std::string::npos)
            return def;
        try
        {
            return std::stoi(s.substr(colon + 1));
        }
        catch (...)
        {
            return def;
        }
    };

    auto extract_bool_in = [](const std::string& s, const std::string& key, bool def) -> bool
    {
        auto pos = json_find_key(s, key);
        if (pos == std::string::npos)
            return def;
        auto colon = s.find(':', pos + key.size() + 2);
        if (colon == std::string::npos)
            return def;
        size_t p = colon + 1;
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t'))
            ++p;
        if (s.compare(p, 4, "true") == 0)
            return true;
        if (s.compare(p, 5, "false") == 0)
            return false;
        return def;
    };

    auto extract_string_in = [](const std::string& s, const std::string& key) -> std::string
    {
        auto pos = json_find_key(s, key);
        if (pos == std::string::npos)
            return {};
        auto colon = s.find(':', pos + key.size() + 2);
        if (colon == std::string::npos)
            return {};
        auto q1 = s.find('"', colon + 1);
        if (q1 == std::string::npos)
            return {};
        auto q2 = s.find('"', q1 + 1);
        if (q2 == std::string::npos)
            return {};
        return s.substr(q1 + 1, q2 - q1 - 1);
    };

    duration_       = extract_float_in(json, "duration", 10.0f);
    fps_            = extract_float_in(json, "fps", 60.0f);
    playback_speed_ = std::clamp(extract_float_in(json, "playback_speed", 1.0f), 0.1f, 8.0f);
    loop_mode_      = static_cast<LoopMode>(extract_int_in(json, "loop_mode", 0));
    snap_mode_      = static_cast<SnapMode>(extract_int_in(json, "snap_mode", 1));
    snap_interval_  = extract_float_in(json, "snap_interval", 0.1f);

    float li = extract_float_in(json, "loop_in", -1.0f);
    float lo = extract_float_in(json, "loop_out", -1.0f);
    if (li >= 0.0f && lo > li)
    {
        loop_in_         = li;
        loop_out_        = lo;
        has_loop_region_ = true;
    }
    else
    {
        has_loop_region_ = false;
    }

    view_start_ = 0.0f;
    view_end_   = duration_;

    // Parse "tracks":[...]
    auto tracks_key = json_find_key(json, "tracks");
    if (tracks_key != std::string::npos)
    {
        auto arr_start = json.find('[', tracks_key);
        if (arr_start != std::string::npos)
        {
            // Find matching closing bracket for tracks array
            int    bracket_depth = 0;
            size_t arr_end       = std::string::npos;
            for (size_t i = arr_start; i < json.size(); ++i)
            {
                if (json[i] == '[')
                    ++bracket_depth;
                else if (json[i] == ']')
                {
                    --bracket_depth;
                    if (bracket_depth == 0)
                    {
                        arr_end = i;
                        break;
                    }
                }
            }
            if (arr_end != std::string::npos)
            {
                tracks_.clear();
                uint32_t max_id = 0;
                size_t   pos    = arr_start + 1;
                while (pos < arr_end)
                {
                    auto obj_start = json.find('{', pos);
                    if (obj_start == std::string::npos || obj_start >= arr_end)
                        break;
                    int    depth   = 0;
                    size_t obj_end = std::string::npos;
                    for (size_t i = obj_start; i < arr_end; ++i)
                    {
                        if (json[i] == '{')
                            ++depth;
                        else if (json[i] == '}')
                        {
                            --depth;
                            if (depth == 0)
                            {
                                obj_end = i;
                                break;
                            }
                        }
                    }
                    if (obj_end == std::string::npos)
                        break;

                    const std::string tobj = json.substr(obj_start, obj_end - obj_start + 1);
                    TimelineTrack     tr;
                    tr.id = static_cast<uint32_t>(
                        std::max(1, extract_int_in(tobj, "id", static_cast<int>(max_id + 1))));
                    tr.channel_id =
                        static_cast<uint32_t>(std::max(0, extract_int_in(tobj, "channel_id", 0)));
                    tr.name    = extract_string_in(tobj, "name");
                    tr.visible = extract_bool_in(tobj, "visible", true);
                    tr.locked  = extract_bool_in(tobj, "locked", false);

                    // Parse color array [r,g,b,a]
                    auto col_pos = json_find_key(tobj, "color");
                    if (col_pos != std::string::npos)
                    {
                        auto cb = tobj.find('[', col_pos);
                        auto ce = tobj.find(']', cb);
                        if (cb != std::string::npos && ce != std::string::npos)
                        {
                            float              rgba[4] = {0.0f, 0.8f, 1.0f, 1.0f};
                            std::istringstream cs(tobj.substr(cb + 1, ce - cb - 1));
                            for (int c = 0; c < 4; ++c)
                            {
                                cs >> rgba[c];
                                if (cs.peek() == ',')
                                    cs.ignore();
                            }
                            tr.color = Color{rgba[0], rgba[1], rgba[2], rgba[3]};
                        }
                    }

                    // Parse keyframes array [{"t":...}, ...]
                    auto kf_pos = json_find_key(tobj, "keyframes");
                    if (kf_pos != std::string::npos)
                    {
                        auto kb = tobj.find('[', kf_pos);
                        auto ke = tobj.find(']', kb);
                        if (kb != std::string::npos && ke != std::string::npos)
                        {
                            size_t kp = kb + 1;
                            while (kp < ke)
                            {
                                auto kobj_b = tobj.find('{', kp);
                                if (kobj_b == std::string::npos || kobj_b >= ke)
                                    break;
                                auto kobj_e = tobj.find('}', kobj_b);
                                if (kobj_e == std::string::npos || kobj_e >= ke)
                                    break;
                                const std::string kstr = tobj.substr(kobj_b, kobj_e - kobj_b + 1);
                                KeyframeMarker    kf;
                                kf.time     = extract_float_in(kstr, "t", 0.0f);
                                kf.track_id = tr.id;
                                tr.keyframes.push_back(kf);
                                kp = kobj_e + 1;
                            }
                            std::sort(tr.keyframes.begin(),
                                      tr.keyframes.end(),
                                      [](const KeyframeMarker& a, const KeyframeMarker& b)
                                      { return a.time < b.time; });
                        }
                    }

                    max_id = std::max(max_id, tr.id);
                    tracks_.push_back(std::move(tr));
                    pos = obj_end + 1;
                }
                next_track_id_ = max_id + 1;
            }
        }
    }

    // Deserialize interpolator data if present
    if (interpolator_)
    {
        auto interp_pos = json.find("\"interpolator\":");
        if (interp_pos != std::string::npos)
        {
            interp_pos += 15;   // skip "interpolator":
            auto brace = json.find('{', interp_pos);
            if (brace != std::string::npos)
            {
                int    depth = 0;
                size_t start = brace;
                for (size_t i = brace; i < json.size(); ++i)
                {
                    if (json[i] == '{')
                        depth++;
                    else if (json[i] == '}')
                    {
                        depth--;
                        if (depth == 0)
                        {
                            interpolator_->deserialize(json.substr(start, i - start + 1));
                            break;
                        }
                    }
                }
            }
        }
    }

    return true;
}

// ─── ImGui Drawing ───────────────────────────────────────────────────────────

#ifdef SPECTRA_USE_IMGUI

void TimelineEditor::draw(float width, float height)
{
    std::lock_guard lock(mutex_);

    namespace tk       = spectra::ui::tokens;
    const auto& colors = spectra::ui::theme();

    // Color → ImU32 helper (generic over spectra::Color and spectra::ui::Color).
    auto col = [](const auto& c, float a) -> ImU32
    {
        return IM_COL32(static_cast<int>(c.r * 255.0f),
                        static_cast<int>(c.g * 255.0f),
                        static_cast<int>(c.b * 255.0f),
                        static_cast<int>(a * 255.0f));
    };

    if (width < 1.0f || height < 1.0f)
        return;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##timeline_editor",
                      ImVec2(width, height),
                      ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const float track_height      = tk::TIMELINE_TRACK_HEIGHT;
    const float ruler_height      = tk::TIMELINE_RULER_HEIGHT;
    const float track_label_width = tk::TIMELINE_LABEL_WIDTH;
    const float label_pad_x       = tk::SPACE_3;   // shared left inset for TRACKS + names

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImVec2      origin    = ImGui::GetCursorScreenPos();
    float       right_x   = origin.x + width;

    float timeline_width = std::max(1.0f, width - track_label_width);
    float time_range     = view_end_ - view_start_;
    if (time_range <= 0.0f)
        time_range = 1.0f;
    float px_per_sec = timeline_width / time_range;

    // Offset from child origin to lane x for time t (excludes origin.x).
    auto time_to_lane_x = [&](float t) -> float
    { return track_label_width + (t - view_start_) * px_per_sec; };
    auto time_to_screen_x = [&](float t) -> float { return origin.x + time_to_lane_x(t); };

    const float tracks_content_h = static_cast<float>(tracks_.size()) * track_height;
    const float tracks_view_h    = std::max(0.0f, height - ruler_height);

    // ─── Time ruler (fixed strip) ─────────────────────────────────────
    const float ruler_y = origin.y;
    draw_list->AddRectFilled(ImVec2(origin.x, ruler_y),
                             ImVec2(origin.x + track_label_width, ruler_y + ruler_height),
                             col(colors.bg_secondary, 0.9f));
    draw_list->AddRectFilled(ImVec2(origin.x + track_label_width, ruler_y),
                             ImVec2(right_x, ruler_y + ruler_height),
                             col(colors.bg_tertiary, 0.85f));
    draw_list->AddText(ImVec2(origin.x + label_pad_x,
                              ruler_y + (ruler_height - ImGui::GetTextLineHeight()) * 0.5f),
                       col(colors.text_tertiary, 1.0f),
                       "TRACKS");
    draw_list->AddLine(ImVec2(origin.x, ruler_y + ruler_height),
                       ImVec2(right_x, ruler_y + ruler_height),
                       col(colors.border_subtle, 0.6f),
                       1.0f);
    // Gutter / lanes divider continues through the track viewport below.
    draw_list->AddLine(ImVec2(origin.x + track_label_width, ruler_y),
                       ImVec2(origin.x + track_label_width, ruler_y + height),
                       col(colors.accent, 0.22f),
                       1.0f);

    // Tick marks (check > 600 before > 300 so high-zoom ticks work!)
    float tick_spacing = 1.0f;
    if (px_per_sec < 30.0f)
        tick_spacing = 5.0f;
    else if (px_per_sec < 60.0f)
        tick_spacing = 2.0f;
    else if (px_per_sec > 600.0f)
        tick_spacing = 0.1f;
    else if (px_per_sec > 300.0f)
        tick_spacing = 0.5f;

    auto snap_unlocked = [&](float t_val) -> float
    {
        if (ImGui::GetIO().KeyAlt)
            return std::clamp(t_val, 0.0f, duration_);
        float snapped = t_val;
        if (snap_mode_ == SnapMode::Frame && fps_ > 0.0f)
            snapped = std::round(t_val * fps_) / fps_;
        else if (snap_mode_ == SnapMode::Beat && snap_interval_ > 0.0f)
            snapped = std::round(t_val / snap_interval_) * snap_interval_;
        return std::clamp(snapped, 0.0f, duration_);
    };

    float t = std::floor(view_start_ / tick_spacing) * tick_spacing;
    while (t <= view_end_)
    {
        float px     = time_to_screen_x(t);
        bool  major  = std::abs(std::fmod(t, tick_spacing * 5.0f)) < 0.001f;
        float tick_h = major ? ruler_height * 0.55f : ruler_height * 0.30f;
        draw_list->AddLine(ImVec2(px, ruler_y + ruler_height - tick_h),
                           ImVec2(px, ruler_y + ruler_height),
                           col(colors.text_tertiary, major ? 0.7f : 0.35f),
                           1.0f);
        if (major)
        {
            const std::string buf = std::format("{:.1f}s", t);
            draw_list->AddText(ImVec2(px + 3.0f, ruler_y + 3.0f),
                               col(colors.text_secondary, 0.85f),
                               buf.c_str());
        }
        t += tick_spacing;
    }

    // Ruler click-to-scrub (respects snap mode; hold Alt for free scrub)
    ImGui::SetCursorScreenPos(ImVec2(origin.x + track_label_width, ruler_y));
    ImGui::InvisibleButton("##ruler_scrub", ImVec2(timeline_width, ruler_height));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Click or drag to scrub playhead (hold Alt for unsnapped)");
    if (ImGui::IsItemActive())
    {
        float mx      = ImGui::GetIO().MousePos.x - origin.x;
        float t_click = view_start_ + (mx - track_label_width) / px_per_sec;
        playhead_     = snap_unlocked(t_click);
        if (interpolator_)
            interpolator_->evaluate(playhead_);
        if (camera_animator_)
            camera_animator_->evaluate_at(playhead_);
        if (on_scrub_)
            on_scrub_(playhead_);
    }

    // ─── Scrollable track lanes ───────────────────────────────────────
    ImGui::SetCursorScreenPos(ImVec2(origin.x, ruler_y + ruler_height));
    ImGui::BeginChild("##timeline_tracks",
                      ImVec2(width, tracks_view_h),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_None);

    ImDrawList* tracks_dl     = ImGui::GetWindowDrawList();
    ImVec2      tracks_origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##tracks_canvas",
                           ImVec2(width, std::max(tracks_view_h, tracks_content_h)));
    const bool     tracks_hovered = ImGui::IsItemHovered();
    const ImGuiIO& io             = ImGui::GetIO();
    const ImVec2   mouse          = io.MousePos;
    const float    canvas_bottom  = tracks_origin.y + std::max(tracks_view_h, tracks_content_h);

    auto screen_x_to_time = [&](float sx) -> float
    { return view_start_ + (sx - tracks_origin.x - track_label_width) / px_per_sec; };

    // Ctrl+Wheel zooms timeline view around cursor
    if (tracks_hovered && io.KeyCtrl && io.MouseWheel != 0.0f)
    {
        const float cursor_t = screen_x_to_time(mouse.x);
        const float zfactor  = std::pow(1.15f, -io.MouseWheel);
        float new_span  = std::clamp(time_range * zfactor, 0.25f, std::max(duration_ * 2.0f, 1.0f));
        const float rel = (time_range > 1e-6f) ? ((cursor_t - view_start_) / time_range) : 0.5f;
        view_start_ =
            std::clamp(cursor_t - rel * new_span, 0.0f, std::max(0.0f, duration_ - new_span));
        view_end_ = view_start_ + new_span;
    }

    // Middle-drag or Shift+Left-drag pans visible time range
    if (tracks_hovered
        && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)
            || (io.KeyShift && ImGui::IsMouseClicked(ImGuiMouseButton_Left)
                && mouse.x > tracks_origin.x + track_label_width)))
    {
        pan_dragging_ = true;
        pan_last_x_   = mouse.x;
    }
    if (pan_dragging_)
    {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Middle)
            || (io.KeyShift && ImGui::IsMouseDown(ImGuiMouseButton_Left)))
        {
            const float dx_t = -(mouse.x - pan_last_x_) / px_per_sec;
            pan_last_x_      = mouse.x;
            const float span = view_end_ - view_start_;
            view_start_ = std::clamp(view_start_ + dx_t, 0.0f, std::max(0.0f, duration_ - span));
            view_end_   = view_start_ + span;
        }
        else
        {
            pan_dragging_ = false;
        }
    }

    // Left-click interaction on track gutter toggles & keyframe diamonds
    if (tracks_hovered && !pan_dragging_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        const float rel_y = mouse.y - tracks_origin.y;
        const int   ti    = (rel_y >= 0.0f) ? static_cast<int>(rel_y / track_height) : -1;
        if (ti >= 0 && static_cast<size_t>(ti) < tracks_.size())
        {
            auto&       track  = tracks_[static_cast<size_t>(ti)];
            const float y      = tracks_origin.y + static_cast<float>(ti) * track_height;
            const float dot_cx = tracks_origin.x + label_pad_x + 6.0f;
            const float dot_cy = y + track_height * 0.5f;
            const float lock_x = tracks_origin.x + track_label_width - 14.0f;

            if (mouse.x < tracks_origin.x + track_label_width)
            {
                // Visibility toggle (color dot) or Lock toggle (right edge of gutter)
                if (std::abs(mouse.x - lock_x) <= 10.0f)
                    track.locked = !track.locked;
                else if (std::abs(mouse.x - dot_cx) <= 12.0f)
                    track.visible = !track.visible;
            }
            else if (!track.locked)
            {
                // Hit-test keyframe diamonds on this track
                KeyframeMarker* hit_kf = nullptr;
                float           best_d = 9.0f;
                for (auto& kf : track.keyframes)
                {
                    const float kf_px = tracks_origin.x + time_to_lane_x(kf.time);
                    const float d     = std::hypot(mouse.x - kf_px, mouse.y - dot_cy);
                    if (d < best_d)
                    {
                        best_d = d;
                        hit_kf = &kf;
                    }
                }
                if (hit_kf)
                {
                    if (io.KeyShift)
                    {
                        hit_kf->selected = !hit_kf->selected;
                    }
                    else if (!hit_kf->selected)
                    {
                        for (auto& ot : tracks_)
                            for (auto& okf : ot.keyframes)
                                okf.selected = false;
                        hit_kf->selected = true;
                    }
                    fire_selection_change();
                    kf_dragging_     = true;
                    kf_drag_start_t_ = screen_x_to_time(mouse.x);
                    kf_drag_last_dt_ = 0.0f;
                    kf_drag_originals_.clear();
                    for (const auto& ot : tracks_)
                    {
                        if (ot.locked)
                            continue;
                        for (const auto& okf : ot.keyframes)
                            if (okf.selected)
                                kf_drag_originals_.emplace_back(ot.id, okf.time);
                    }
                }
                else if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    // Double-click empty lane adds a keyframe at snapped time
                    const float t_new = snap_unlocked(screen_x_to_time(mouse.x));
                    bool        dup   = false;
                    for (const auto& kf : track.keyframes)
                        if (std::abs(kf.time - t_new) < 0.001f)
                            dup = true;
                    if (!dup)
                    {
                        KeyframeMarker kf;
                        kf.time     = t_new;
                        kf.track_id = track.id;
                        kf.selected = true;
                        for (auto& ot : tracks_)
                            for (auto& okf : ot.keyframes)
                                okf.selected = false;
                        track.keyframes.push_back(kf);
                        std::sort(track.keyframes.begin(),
                                  track.keyframes.end(),
                                  [](const KeyframeMarker& a, const KeyframeMarker& b)
                                  { return a.time < b.time; });
                        if (interpolator_ && track.channel_id != 0)
                        {
                            const float cur_val =
                                interpolator_->evaluate_channel(track.channel_id, t_new);
                            interpolator_->add_keyframe(track.channel_id,
                                                        TypedKeyframe(t_new, cur_val));
                        }
                        if (on_keyframe_added_)
                            on_keyframe_added_(track.id, t_new);
                        fire_selection_change();
                    }
                }
                else
                {
                    if (!io.KeyShift)
                    {
                        for (auto& ot : tracks_)
                            for (auto& okf : ot.keyframes)
                                okf.selected = false;
                        fire_selection_change();
                    }
                    box_selecting_ = true;
                    box_start_x_   = mouse.x;
                    box_start_y_   = mouse.y;
                }
            }
        }
        else if (mouse.x > tracks_origin.x + track_label_width)
        {
            if (!io.KeyShift)
            {
                for (auto& ot : tracks_)
                    for (auto& okf : ot.keyframes)
                        okf.selected = false;
                fire_selection_change();
            }
            box_selecting_ = true;
            box_start_x_   = mouse.x;
            box_start_y_   = mouse.y;
        }
    }

    // Drag selected keyframes horizontally
    if (kf_dragging_)
    {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            const float cur_t  = screen_x_to_time(mouse.x);
            const float raw_dt = cur_t - kf_drag_start_t_;
            const float dt_snapped =
                snap_unlocked(kf_drag_start_t_ + raw_dt) - snap_unlocked(kf_drag_start_t_);
            if (std::abs(dt_snapped - kf_drag_last_dt_) > 1e-4f)
            {
                const float delta = dt_snapped - kf_drag_last_dt_;
                kf_drag_last_dt_  = dt_snapped;
                for (auto& tr : tracks_)
                {
                    if (tr.locked)
                        continue;
                    bool moved = false;
                    for (auto& kf : tr.keyframes)
                    {
                        if (kf.selected)
                        {
                            const float old_t = kf.time;
                            const float new_t = std::clamp(kf.time + delta, 0.0f, duration_);
                            if (interpolator_ && tr.channel_id != 0)
                            {
                                if (auto* ch = interpolator_->channel(tr.channel_id))
                                {
                                    auto& tkfs =
                                        const_cast<std::vector<TypedKeyframe>&>(ch->keyframes());
                                    for (auto& tkf : tkfs)
                                    {
                                        if (std::abs(tkf.time - old_t) < 0.002f)
                                        {
                                            tkf.time = new_t;
                                            break;
                                        }
                                    }
                                    std::sort(tkfs.begin(),
                                              tkfs.end(),
                                              [](const TypedKeyframe& a, const TypedKeyframe& b)
                                              { return a.time < b.time; });
                                }
                            }
                            kf.time = new_t;
                            moved   = true;
                        }
                    }
                    if (moved)
                    {
                        std::sort(tr.keyframes.begin(),
                                  tr.keyframes.end(),
                                  [](const KeyframeMarker& a, const KeyframeMarker& b)
                                  { return a.time < b.time; });
                    }
                }
            }
        }
        else
        {
            kf_dragging_ = false;
            kf_drag_originals_.clear();
            if (interpolator_)
                interpolator_->evaluate(playhead_);
        }
    }

    // Complete box selection on release
    if (box_selecting_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        const float x0 = std::min(box_start_x_, mouse.x);
        const float x1 = std::max(box_start_x_, mouse.x);
        const float y0 = std::min(box_start_y_, mouse.y);
        const float y1 = std::max(box_start_y_, mouse.y);
        if (x1 - x0 > 3.0f || y1 - y0 > 3.0f)
        {
            const float t_min = screen_x_to_time(x0);
            const float t_max = screen_x_to_time(x1);
            for (size_t i = 0; i < tracks_.size(); ++i)
            {
                const float cy = tracks_origin.y + (static_cast<float>(i) + 0.5f) * track_height;
                if (cy < y0 || cy > y1)
                    continue;
                for (auto& kf : tracks_[i].keyframes)
                {
                    if (kf.time >= t_min && kf.time <= t_max)
                        kf.selected = true;
                }
            }
            fire_selection_change();
        }
        box_selecting_ = false;
    }

    // Delete key removes selected keyframes (on unlocked tracks)
    if (tracks_hovered
        && (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)))
    {
        bool any_deleted = false;
        for (auto& tr : tracks_)
        {
            if (tr.locked)
                continue;
            auto it = tr.keyframes.begin();
            while (it != tr.keyframes.end())
            {
                if (it->selected)
                {
                    const float removed_t = it->time;
                    if (interpolator_ && tr.channel_id != 0)
                        interpolator_->remove_keyframe(tr.channel_id, removed_t);
                    it          = tr.keyframes.erase(it);
                    any_deleted = true;
                    if (on_keyframe_removed_)
                        on_keyframe_removed_(tr.id, removed_t);
                }
                else
                {
                    ++it;
                }
            }
        }
        if (any_deleted)
            fire_selection_change();
    }

    // Recessed gutter background for the full scrollable content height.
    tracks_dl->AddRectFilled(ImVec2(tracks_origin.x, tracks_origin.y),
                             ImVec2(tracks_origin.x + track_label_width, canvas_bottom),
                             col(colors.bg_primary, 0.45f));

    if (tracks_.empty())
    {
        const char* hint =
            "No animation tracks yet — double-click a track lane or open Curve Editor";
        const ImVec2 hsz = ImGui::CalcTextSize(hint);
        const float  cx  = tracks_origin.x + track_label_width + (timeline_width - hsz.x) * 0.5f;
        const float  cy  = tracks_origin.y + (tracks_view_h - hsz.y) * 0.5f;
        tracks_dl->AddText(ImVec2(std::max(tracks_origin.x + track_label_width + 8.0f, cx), cy),
                           col(colors.text_tertiary, 0.85f),
                           hint);
    }

    for (size_t i = 0; i < tracks_.size(); ++i)
    {
        auto& track = tracks_[i];
        float y     = tracks_origin.y + static_cast<float>(i) * track_height;

        ImU32 lane_bg =
            (i % 2 == 0) ? col(colors.bg_secondary, 0.0f) : col(colors.bg_tertiary, 0.25f);
        tracks_dl->AddRectFilled(ImVec2(tracks_origin.x + track_label_width, y),
                                 ImVec2(tracks_origin.x + width, y + track_height),
                                 lane_bg);
        tracks_dl->AddLine(ImVec2(tracks_origin.x, y + track_height),
                           ImVec2(tracks_origin.x + width, y + track_height),
                           col(colors.border_subtle, 0.30f),
                           1.0f);

        // Color accent strip + clickable visibility dot aligned with the TRACKS label column.
        tracks_dl->AddRectFilled(ImVec2(tracks_origin.x, y + 4.0f),
                                 ImVec2(tracks_origin.x + 3.0f, y + track_height - 4.0f),
                                 col(track.color, track.visible ? 0.95f : 0.35f),
                                 1.5f);
        float dot_cx = tracks_origin.x + label_pad_x + 6.0f;
        float dot_cy = y + track_height * 0.5f;
        if (track.visible)
            tracks_dl->AddCircleFilled(ImVec2(dot_cx, dot_cy), 4.0f, col(track.color, 1.0f));
        else
            tracks_dl->AddCircle(ImVec2(dot_cx, dot_cy), 4.0f, col(track.color, 0.45f), 12, 1.2f);
        ImU32 label_col =
            track.visible ? col(colors.text_primary, 0.95f) : col(colors.text_tertiary, 0.5f);
        tracks_dl->AddText(ImVec2(tracks_origin.x + label_pad_x + 16.0f,
                                  dot_cy - ImGui::GetTextLineHeight() * 0.5f),
                           label_col,
                           track.name.c_str());

        const float lock_x = tracks_origin.x + track_label_width - 18.0f;
        tracks_dl->AddText(
            ImVec2(lock_x, dot_cy - ImGui::GetTextLineHeight() * 0.5f),
            track.locked ? col(colors.warning, 0.95f) : col(colors.text_tertiary, 0.35f),
            track.locked ? "L" : "U");

        if (tracks_hovered && mouse.y >= y && mouse.y < y + track_height
            && mouse.x < tracks_origin.x + track_label_width)
        {
            if (std::abs(mouse.x - (lock_x + 4.0f)) <= 10.0f)
                ImGui::SetTooltip("%s", track.locked ? "Unlock track" : "Lock track");
            else if (std::abs(mouse.x - dot_cx) <= 12.0f)
                ImGui::SetTooltip("%s", track.visible ? "Mute / hide track" : "Show track");
        }

        ImU32 kf_color = col(track.color, track.color.a);
        for (auto& kf : track.keyframes)
        {
            float kf_px = tracks_origin.x + time_to_lane_x(kf.time);
            if (kf_px < tracks_origin.x + track_label_width)
                continue;
            float kf_cy = y + track_height * 0.5f;
            float sz    = kf.selected ? 6.0f : 4.5f;

            tracks_dl->AddQuadFilled(ImVec2(kf_px, kf_cy - sz),
                                     ImVec2(kf_px + sz, kf_cy),
                                     ImVec2(kf_px, kf_cy + sz),
                                     ImVec2(kf_px - sz, kf_cy),
                                     kf.selected ? col(colors.accent, 1.0f) : kf_color);

            if (kf.selected)
            {
                tracks_dl->AddQuad(ImVec2(kf_px, kf_cy - sz - 1),
                                   ImVec2(kf_px + sz + 1, kf_cy),
                                   ImVec2(kf_px, kf_cy + sz + 1),
                                   ImVec2(kf_px - sz - 1, kf_cy),
                                   col(colors.text_primary, 0.85f));
            }
        }
    }

    if (box_selecting_)
    {
        tracks_dl->AddRectFilled(ImVec2(box_start_x_, box_start_y_),
                                 mouse,
                                 col(colors.accent, 0.14f));
        tracks_dl->AddRect(ImVec2(box_start_x_, box_start_y_), mouse, col(colors.accent, 0.75f));
    }

    // Loop region overlay (tracks viewport only).
    if (has_loop_region_)
    {
        float li_px = tracks_origin.x + time_to_lane_x(loop_in_);
        float lo_px = tracks_origin.x + time_to_lane_x(loop_out_);
        tracks_dl->AddRectFilled(ImVec2(li_px, tracks_origin.y),
                                 ImVec2(lo_px, canvas_bottom),
                                 col(colors.accent, 0.10f));
        tracks_dl->AddLine(ImVec2(li_px, tracks_origin.y),
                           ImVec2(li_px, canvas_bottom),
                           col(colors.accent, 0.5f),
                           1.0f);
        tracks_dl->AddLine(ImVec2(lo_px, tracks_origin.y),
                           ImVec2(lo_px, canvas_bottom),
                           col(colors.accent, 0.5f),
                           1.0f);
    }

    ImGui::EndChild();

    // ─── Playhead (spans ruler + visible track viewport) ──────────────
    float ph_px = time_to_screen_x(playhead_);
    if (ph_px >= origin.x + track_label_width)
    {
        const float ph_bottom = ruler_y + height;
        draw_list->AddLine(ImVec2(ph_px, ruler_y),
                           ImVec2(ph_px, ph_bottom),
                           col(colors.accent, 0.20f),
                           4.0f);
        draw_list->AddLine(ImVec2(ph_px, ruler_y),
                           ImVec2(ph_px, ph_bottom),
                           col(colors.accent, 0.95f),
                           1.5f);
        draw_list->AddTriangleFilled(ImVec2(ph_px - 6.0f, ruler_y),
                                     ImVec2(ph_px + 6.0f, ruler_y),
                                     ImVec2(ph_px, ruler_y + 9.0f),
                                     col(colors.accent, 1.0f));
    }

    // Loop region tint on the ruler strip (matches lane overlay).
    if (has_loop_region_)
    {
        float li_px = time_to_screen_x(loop_in_);
        float lo_px = time_to_screen_x(loop_out_);
        draw_list->AddRectFilled(ImVec2(li_px, ruler_y),
                                 ImVec2(lo_px, ruler_y + ruler_height),
                                 col(colors.accent, 0.10f));
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra
