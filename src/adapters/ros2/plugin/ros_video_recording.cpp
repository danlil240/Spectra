#include "plugin/ros_video_recording.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>

#include "ui/animation/recording_export.hpp"
#include "ui/dialogs/file_dialog.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

namespace
{
constexpr double kMaxFps     = 120.0;
constexpr double kMaxSeconds = 3600.0;

constexpr const char* kNoMp4 = "MP4 needs the ffmpeg program, which was not found";
}   // namespace

std::string default_video_path(RosVideoFormat format)
{
    const std::time_t now = std::time(nullptr);
    std::tm           tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char stamp[64];
    std::strftime(stamp, sizeof(stamp), "spectra_%Y-%m-%d_%H-%M-%S", &tm);
    std::string name = stamp;
    if (format != RosVideoFormat::Png)
        name += format == RosVideoFormat::Gif ? ".gif" : ".mp4";
    const char* home = std::getenv("HOME");
    return home && *home ? (std::filesystem::path(home) / name).string() : name;
}

bool mp4_available()
{
#ifdef SPECTRA_USE_FFMPEG
    // Frames are piped to the ffmpeg program.
    const char* env = std::getenv("PATH");
    #ifdef _WIN32
    constexpr char kSeparator = ';';
    constexpr char kProgram[] = "ffmpeg.exe";
    #else
    constexpr char kSeparator = ':';
    constexpr char kProgram[] = "ffmpeg";
    #endif
    std::istringstream dirs(env ? env : "");
    for (std::string dir; std::getline(dirs, dir, kSeparator);)
    {
        std::error_code ec;
        if (!dir.empty()
            && std::filesystem::is_regular_file(std::filesystem::path(dir) / kProgram, ec))
            return true;
    }
#endif
    return false;
}

RosVideoRecording::RosVideoRecording(Actions actions) : actions_(std::move(actions))
{
    format_ = static_cast<int>(mp4_ ? RosVideoFormat::Mp4 : RosVideoFormat::Gif);
}

RosVideoRecording::~RosVideoRecording()
{
    if (active())
        session_->finish();   // keeps what was recorded
}

bool RosVideoRecording::active() const
{
    return session_ && session_->is_active();
}

uint32_t RosVideoRecording::frames() const
{
    return session_ ? session_->current_frame() : 0;
}

bool RosVideoRecording::start(const RosVideoOptions& options, std::string& error)
{
    if (active())
    {
        error = "A video is being recorded already";
        return false;
    }
    mp4_ = mp4_available();
    if (options.format == RosVideoFormat::Mp4 && !mp4_)
    {
        error = kNoMp4;
        return false;
    }
    RecordingConfig config;
    if (!actions_.size(config.width, config.height))
    {
        error = "The window has no picture yet";
        return false;
    }
    // MP4 needs even sizes; the last row or column is left out.
    config.width  = std::max(2u, config.width & ~1u);
    config.height = std::max(2u, config.height & ~1u);
    path_ =
        options.path.empty() ? default_video_path(options.format) : expand_user_path(options.path);
    fps_               = std::clamp(options.fps, 1.0, kMaxFps);
    config.output_path = path_;
    config.fps         = static_cast<float>(fps_);
    config.end_time    = static_cast<float>(std::clamp(options.seconds, 0.1, kMaxSeconds));
    config.format      = options.format == RosVideoFormat::Mp4   ? RecordingFormat::MP4
                         : options.format == RosVideoFormat::Gif ? RecordingFormat::GIF
                                                                 : RecordingFormat::PNG_Sequence;

    config.gif_dither = false;   // much slower, and of no use for flat UI colours

    due_s_         = 0.0;
    picture_fresh_ = false;
    session_       = std::make_unique<RecordingSession>();
    const auto frame =
        [this](uint32_t, float, uint8_t* out, uint32_t width, uint32_t height) -> bool
    {
        if (!picture_fresh_)
        {
            picture_.resize(size_t{width} * height * 4);
            if (!actions_.grab(picture_.data(), width, height))
                return false;
            picture_fresh_ = true;
        }
        std::memcpy(out, picture_.data(), picture_.size());
        return true;
    };
    if (session_->begin(config, frame))
        return true;
    error = session_->error();
    session_.reset();
    return false;
}

void RosVideoRecording::tick(double dt)
{
    if (!active())
        return;
    picture_fresh_ = false;
    due_s_ += std::max(0.0, dt);
    while (active() && due_s_ + 1e-9 >= 1.0 / fps_)
    {
        due_s_ -= 1.0 / fps_;
        if (!session_->advance())
            finish();
    }
}

void RosVideoRecording::stop()
{
    if (active())
        finish();
}

void RosVideoRecording::toggle()
{
    if (active())
    {
        stop();
        return;
    }
    std::string error;
    if (!start({path_buf_, static_cast<RosVideoFormat>(format_), fps_field_, seconds_field_}, error)
        && actions_.done)
        actions_.done(false, error);
}

void RosVideoRecording::finish()
{
    const bool ok = session_->finish();
    picture_      = {};
    if (actions_.done)
        actions_.done(ok, ok ? path_ : session_->error());
}

void RosVideoRecording::draw(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::Begin("Record Video", p_open))
    {
        ImGui::End();
        return;
    }
    if (active())
    {
        const RecordingProgress progress = session_->progress();
        ImGui::TextWrapped("%s", path_.c_str());
        ImGui::ProgressBar(progress.percent / 100.0f);
        ImGui::TextDisabled("Frame %u of %u", progress.current_frame, progress.total_frames);
        if (ImGui::Button("Stop"))
            stop();
        ImGui::End();
        return;
    }

    if (ImGui::Button("Record"))
        toggle();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Records this window as it looks, with its panels");
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 4.0f);
    ImGui::InputTextWithHint("File", "~/spectra_<date>_<time>", path_buf_, sizeof(path_buf_));
    const float field_w = ImGui::GetFontSize() * 8.0f;
    ImGui::SetNextItemWidth(field_w);
    ImGui::Combo("Format", &format_, "MP4\0GIF\0Pictures (PNG)\0");
    if (format_ == static_cast<int>(RosVideoFormat::Mp4) && !mp4_)
        ImGui::TextDisabled("%s", kNoMp4);
    ImGui::SetNextItemWidth(field_w);
    ImGui::InputDouble("Length (s)", &seconds_field_, 0.0, 0.0, "%g");
    ImGui::SetNextItemWidth(field_w);
    ImGui::InputDouble("Frames/s", &fps_field_, 0.0, 0.0, "%g");
    ImGui::End();
#else
    (void)p_open;
#endif
}

}   // namespace spectra::adapters::ros2
