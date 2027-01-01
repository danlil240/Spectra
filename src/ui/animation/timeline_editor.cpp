#include "ui/animation/timeline_editor.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#ifdef SPECTRA_USE_IMGUI
    #include "imgui.h"

    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/overlay_scale.hpp"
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
    start_playing();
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
        start_playing();
    }
    fire_playback_change();
}

void TimelineEditor::start_playing()
{
    if (state_ == PlaybackState::Stopped)
        ping_pong_dir_ = 1;
    // From where the playhead is; at the end there is nothing left to play.
    if (state_ != PlaybackState::Playing && loop_mode_ == LoopMode::None
        && playhead_ >= effective_loop_out())
        playhead_ = 0.0f;
    state_ = PlaybackState::Playing;
}

TimelineEditor::Playback TimelineEditor::playback() const
{
    std::lock_guard lock(mutex_);
    return {.state           = state_,
            .duration        = duration_,
            .fps             = fps_,
            .speed           = playback_speed_,
            .loop_mode       = loop_mode_,
            .direction       = ping_pong_dir_,
            .has_loop_region = has_loop_region_,
            .loop_in         = loop_in_,
            .loop_out        = loop_out_};
}

void TimelineEditor::set_playback(const Playback& playback)
{
    std::lock_guard lock(mutex_);
    state_           = playback.state;
    duration_        = playback.duration;
    fps_             = playback.fps;
    playback_speed_  = playback.speed;
    loop_mode_       = playback.loop_mode;
    ping_pong_dir_   = playback.direction;
    has_loop_region_ = playback.has_loop_region;
    loop_in_         = playback.loop_in;
    loop_out_        = playback.loop_out;
    view_end_        = duration_;
    clamp_playhead();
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
            return true;
        }
        // LoopMode::None — stop at end
        playhead_ = loop_end;
        state_    = PlaybackState::Stopped;
        fire_playback_change();
        return false;
    }

    return true;
}

void TimelineEditor::scrub_to(float time)
{
    std::lock_guard lock(mutex_);
    playhead_ = time;
    clamp_playhead();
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
}

void TimelineEditor::step_backward()
{
    std::lock_guard lock(mutex_);
    if (fps_ <= 0.0f)
        return;
    float frame_dur = 1.0f / fps_;
    playhead_ -= frame_dur;
    clamp_playhead();
}

float TimelineEditor::playback_speed() const
{
    std::lock_guard lock(mutex_);
    return playback_speed_;
}

void TimelineEditor::set_playback_speed(float speed)
{
    std::lock_guard lock(mutex_);
    playback_speed_ = std::clamp(speed, 0.1f, 20.0f);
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

void TimelineEditor::set_time_text(std::function<std::string(float)> text)
{
    std::lock_guard lock(mutex_);
    time_text_ = std::move(text);
}

std::string TimelineEditor::time_text(float time) const
{
    std::lock_guard lock(mutex_);
    return time_text_ ? time_text_(time) : std::format("{:.2f}s", time);
}

void TimelineEditor::set_recorded(bool on, double zero)
{
    std::lock_guard lock(mutex_);
    recorded_ = on;
    zero_     = zero;
}

bool TimelineEditor::recorded() const
{
    std::lock_guard lock(mutex_);
    return recorded_;
}

void TimelineEditor::set_marks(std::vector<Mark> marks)
{
    std::lock_guard lock(mutex_);
    marks_ = std::move(marks);
}

float TimelineEditor::tick_spacing(float pixels_per_second)
{
    if (pixels_per_second > 600.0f)
        return 0.1f;
    if (pixels_per_second > 300.0f)
        return 0.5f;
    if (pixels_per_second >= 60.0f)
        return 1.0f;
    if (pixels_per_second >= 30.0f)
        return 2.0f;
    // Long ranges: ticks at least 18 pixels apart, on whole minutes and hours.
    for (float step : {5.0f, 12.0f, 60.0f, 120.0f, 360.0f, 720.0f, 3600.0f, 17280.0f})
        if (step * pixels_per_second >= 18.0f)
            return step;
    return 86400.0f;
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
    return snapped(time);
}

float TimelineEditor::snapped(float time) const
{
    // Caller must hold mutex_
    if (recorded_)
        return time;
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

    const float scale        = spectra::ui::overlay_scale();
    const float ruler_height = tk::TIMELINE_RULER_HEIGHT * scale;

    ImDrawList*  draw_list = ImGui::GetWindowDrawList();
    const ImVec2 origin    = ImGui::GetCursorScreenPos();
    const float  right_x   = origin.x + width;
    const float  ruler_y   = origin.y;
    const float  bottom_y  = origin.y + height;

    float time_range = view_end_ - view_start_;
    if (time_range <= 0.0f)
        time_range = 1.0f;
    const float px_per_sec       = width / time_range;
    auto        time_to_screen_x = [&](float t) -> float
    { return origin.x + (t - view_start_) * px_per_sec; };

    // ─── Time ruler ───────────────────────────────────────────────────
    draw_list->AddRectFilled(ImVec2(origin.x, ruler_y),
                             ImVec2(right_x, ruler_y + ruler_height),
                             col(colors.bg_tertiary, 0.85f));
    draw_list->AddLine(ImVec2(origin.x, ruler_y + ruler_height),
                       ImVec2(right_x, ruler_y + ruler_height),
                       col(colors.border_subtle, 0.6f),
                       1.0f);

    const float spacing = tick_spacing(px_per_sec / scale);
    for (auto i = static_cast<int64_t>(std::floor(view_start_ / spacing));; ++i)
    {
        // The ticks stand at multiples of the spacing, counted from the recording's own zero.
        const double before_first = std::floor(zero_ / spacing);
        const float  t            = static_cast<float>(
            (static_cast<double>(i) + before_first) * static_cast<double>(spacing) - zero_);
        if (t > view_end_)
            break;
        float px     = time_to_screen_x(t);
        bool  major  = (i + static_cast<int64_t>(before_first)) % 5 == 0;
        float tick_h = major ? ruler_height * 0.55f : ruler_height * 0.30f;
        draw_list->AddLine(ImVec2(px, ruler_y + ruler_height - tick_h),
                           ImVec2(px, ruler_y + ruler_height),
                           col(colors.text_tertiary, major ? 0.7f : 0.35f),
                           1.0f);
        if (major && px > origin.x - 1.0f)   // a name cut off at its start is another time
        {
            const std::string buf = time_text_ ? time_text_(t) : std::format("{:.1f}s", t);
            draw_list->AddText(ImVec2(px + 3.0f * scale, ruler_y + 3.0f * scale),
                               col(colors.text_secondary, 0.85f),
                               buf.c_str());
        }
    }

    // ─── Marks of a recording ─────────────────────────────────────────
    const float name_size = ImGui::GetFontSize() * 0.85f;
    const float lane_y    = ruler_y + ruler_height + 1.0f;
    const float lane_h    = std::floor(name_size + 3.0f);
    const Mark* pointed   = nullptr;
    for (const Mark& m : marks_)
    {
        const float x0 = time_to_screen_x(m.t0);
        const float x1 = time_to_screen_x(m.t1);
        if (x1 < origin.x || x0 > right_x)
            continue;
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        if (m.t1 > m.t0)
        {
            const float l = std::max(x0, origin.x);
            const float r = std::min(x1, right_x);
            draw_list->AddRectFilled(ImVec2(l, lane_y),
                                     ImVec2(std::max(r, l + 1.0f), lane_y + lane_h),
                                     col(m.color, 0.38f));
            if (ImGui::CalcTextSize(m.name.c_str()).x * 0.85f + 6.0f <= r - l)
                draw_list->AddText(ImGui::GetFont(),
                                   name_size,
                                   ImVec2(l + 3.0f, lane_y + 1.0f),
                                   col(colors.text_primary, 0.9f),
                                   m.name.c_str());
            if (!pointed && mouse.x >= l && mouse.x < r && mouse.y >= lane_y
                && mouse.y < lane_y + lane_h)
                pointed = &m;
        }
        else
        {
            draw_list->AddLine(ImVec2(x0, lane_y + lane_h + 2.0f),
                               ImVec2(x0, bottom_y),
                               col(m.color, 0.8f),
                               1.5f);
            if (std::abs(mouse.x - x0) <= 4.0f && mouse.y >= lane_y + lane_h && mouse.y < bottom_y)
                pointed = &m;
        }
    }

    // ─── Mouse ────────────────────────────────────────────────────────
    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##timeline_scrub", ImVec2(width, height));
    const bool     hovered          = ImGui::IsItemHovered();
    const bool     held             = ImGui::IsItemActive();
    const ImGuiIO& io               = ImGui::GetIO();
    auto           screen_x_to_time = [&](float sx) -> float
    { return view_start_ + (sx - origin.x) / px_per_sec; };

    if (hovered && !held)
        ui::widgets::tooltip(io.ConfigMacOSXBehaviors
                                 ? "Click or drag to scrub (hold Alt for unsnapped)\n"
                                   "Cmd+wheel zooms, Shift+drag pans"
                                 : "Click or drag to scrub (hold Alt for unsnapped)\n"
                                   "Ctrl+wheel zooms, Shift+drag pans");

    if (hovered
        && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)
            || (io.KeyShift && ImGui::IsMouseClicked(ImGuiMouseButton_Left))))
    {
        pan_dragging_ = true;
        pan_last_x_   = io.MousePos.x;
    }
    if (pan_dragging_ && !held && !ImGui::IsMouseDown(ImGuiMouseButton_Middle))
        pan_dragging_ = false;

    if (pan_dragging_)
    {
        const float span = view_end_ - view_start_;
        view_start_      = std::clamp(view_start_ - (io.MousePos.x - pan_last_x_) / px_per_sec,
                                 0.0f,
                                 std::max(0.0f, duration_ - span));
        view_end_        = view_start_ + span;
        pan_last_x_      = io.MousePos.x;
    }
    else if (held)
    {
        const float at = screen_x_to_time(io.MousePos.x);
        playhead_      = std::clamp(io.KeyAlt ? at : snapped(at), 0.0f, duration_);
        if (on_scrub_)
            on_scrub_(playhead_);
    }

    // Ctrl+wheel zooms around the cursor.
    if (hovered && io.KeyCtrl && io.MouseWheel != 0.0f)
    {
        const float cursor_t = screen_x_to_time(io.MousePos.x);
        const float span     = std::clamp(time_range * std::pow(1.15f, -io.MouseWheel),
                                      0.25f,
                                      std::max(duration_ * 2.0f, 1.0f));
        const float rel      = (cursor_t - view_start_) / time_range;
        view_start_ = std::clamp(cursor_t - rel * span, 0.0f, std::max(0.0f, duration_ - span));
        view_end_   = view_start_ + span;
    }

    // ─── Loop region ──────────────────────────────────────────────────
    if (has_loop_region_)
    {
        const float in_x  = time_to_screen_x(loop_in_);
        const float out_x = time_to_screen_x(loop_out_);
        draw_list->AddRectFilled(ImVec2(in_x, ruler_y),
                                 ImVec2(out_x, bottom_y),
                                 col(colors.accent, 0.10f));
        for (const float x : {in_x, out_x})
            draw_list->AddLine(ImVec2(x, ruler_y),
                               ImVec2(x, bottom_y),
                               col(colors.accent, 0.5f),
                               1.0f);
    }

    if (pointed && hovered && !held)   // instead of the help
        ImGui::SetTooltip("%s", pointed->name.c_str());

    // ─── Playhead ─────────────────────────────────────────────────────
    const float ph_px = time_to_screen_x(playhead_);
    if (ph_px >= origin.x)
    {
        draw_list->AddLine(ImVec2(ph_px, ruler_y),
                           ImVec2(ph_px, bottom_y),
                           col(colors.accent, 0.20f),
                           4.0f * scale);
        draw_list->AddLine(ImVec2(ph_px, ruler_y),
                           ImVec2(ph_px, bottom_y),
                           col(colors.accent, 0.95f),
                           1.5f * scale);
        draw_list->AddTriangleFilled(ImVec2(ph_px - 6.0f * scale, ruler_y),
                                     ImVec2(ph_px + 6.0f * scale, ruler_y),
                                     ImVec2(ph_px, ruler_y + 9.0f * scale),
                                     col(colors.accent, 1.0f));
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();
}

#endif   // SPECTRA_USE_IMGUI

}   // namespace spectra
