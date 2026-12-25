#include "plugin/ros_video_recording.hpp"

#include <algorithm>
#include <cctype>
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
constexpr double kMaxFps        = 120.0;
constexpr double kMaxSeconds    = 3600.0;
constexpr double kFirstPictureS = 2.0;   // wait this long for it

constexpr const char* kNoMp4 = "MP4 needs the ffmpeg program, which was not found";

const char* ending_of(RosVideoFormat format)
{
    return format == RosVideoFormat::Mp4 ? ".mp4" : format == RosVideoFormat::Gif ? ".gif" : "";
}

// The mean of 2 x 2 pixels each.  `width` and `height` are those of `out`.
void halve(const std::vector<uint8_t>& full, uint8_t* out, uint32_t width, uint32_t height)
{
    const size_t row = size_t{width} * 8;
    for (size_t y = 0; y < height; ++y)
    {
        const uint8_t* p = full.data() + 2 * y * row;
        for (size_t x = 0; x < width; ++x, p += 8)
            for (size_t c = 0; c < 4; ++c)
                *out++ =
                    static_cast<uint8_t>((p[c] + p[c + 4] + p[row + c] + p[row + c + 4] + 2) / 4);
    }
}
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
    const std::string name = std::string(stamp) + ending_of(format);
    const char*       home = std::getenv("HOME");
    return home && *home ? (std::filesystem::path(home) / name).string() : name;
}

std::string free_video_path(const std::string& wanted, RosVideoFormat format)
{
    namespace fs = std::filesystem;
    fs::path path(wanted);
    if (!path.has_filename())   // "folder/"
        path /= fs::path(default_video_path(format)).filename();
    std::string ending = path.extension().string();
    std::transform(ending.begin(),
                   ending.end(),
                   ending.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const char* video : {".mp4", ".gif", ".m4v", ".mov", ".mkv", ".webm", ".avi"})
        if (ending == video)
            path.replace_extension();
    const std::string name   = path.string();
    std::string       result = name + ending_of(format);
    const auto        taken  = [&result, format]
    {
        std::error_code ec;
        if (format == RosVideoFormat::Png && fs::is_directory(result, ec))
            return !fs::is_empty(result, ec);
        return fs::exists(result, ec);
    };
    for (int n = 2; taken(); ++n)
        result = name + "_" + std::to_string(n) + ending_of(format);
    return result;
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
    use_format_defaults();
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

// A GIF is encoded here, and gets large.
void RosVideoRecording::use_format_defaults()
{
    const bool gif = format_ == static_cast<int>(RosVideoFormat::Gif);
    fps_field_     = gif ? 15.0 : 30.0;
    half_size_     = gif;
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
    // MP4 needs even sizes; the last rows and columns are left out.
    shrink_       = options.half_size ? 2 : 1;
    config.width  = std::max(2u, (config.width / shrink_) & ~1u);
    config.height = std::max(2u, (config.height / shrink_) & ~1u);
    width_        = config.width;
    height_       = config.height;
    path_         = free_video_path(
        options.path.empty() ? default_video_path(options.format) : expand_user_path(options.path),
        options.format);
    fps_               = std::clamp(options.fps, 1.0, kMaxFps);
    config.output_path = path_;
    config.fps         = static_cast<float>(fps_);
    config.end_time    = static_cast<float>(std::clamp(options.seconds, 0.1, kMaxSeconds));
    config.format      = options.format == RosVideoFormat::Mp4   ? RecordingFormat::MP4
                         : options.format == RosVideoFormat::Gif ? RecordingFormat::GIF
                                                                 : RecordingFormat::PNG_Sequence;

    config.gif_dither = false;   // much slower, and of no use for flat UI colours

    due_s_         = 0.0;
    waited_s_      = 0.0;
    picture_fresh_ = false;
    session_       = std::make_unique<RecordingSession>();
    const auto frame =
        [this](uint32_t, float, uint8_t* out, uint32_t width, uint32_t height) -> bool
    {
        if (!grab_picture(width, height))
            return false;
        std::memcpy(out, picture_.data(), picture_.size());
        return true;
    };
    if (session_->begin(config, frame))
        return true;
    error = session_->error();
    session_.reset();
    return false;
}

bool RosVideoRecording::grab_picture(uint32_t width, uint32_t height)
{
    if (picture_fresh_)
        return true;
    picture_.resize(size_t{width} * height * 4);
    std::vector<uint8_t>& grabbed = shrink_ == 1 ? picture_ : full_picture_;
    grabbed.resize(picture_.size() * shrink_ * shrink_);
    if (!actions_.grab(grabbed.data(), width * shrink_, height * shrink_))
        return false;
    if (shrink_ == 2)
        halve(full_picture_, picture_.data(), width, height);
    picture_fresh_ = true;
    return true;
}

void RosVideoRecording::tick(double dt)
{
    if (!active())
        return;
    picture_fresh_ = false;
    if (session_->current_frame() == 0 && !grab_picture(width_, height_))
    {
        // The recording starts with the first picture.
        waited_s_ += std::max(0.0, dt);
        if (waited_s_ < kFirstPictureS)
            return;
    }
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
    if (!start({path_buf_,
                static_cast<RosVideoFormat>(format_),
                fps_field_,
                seconds_field_,
                half_size_},
               error)
        && actions_.done)
        actions_.done(false, error);
}

void RosVideoRecording::finish()
{
    const bool ok = session_->finish();
    picture_      = {};
    full_picture_ = {};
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
    if (ImGui::Combo("Format", &format_, "MP4\0GIF\0Pictures (PNG)\0"))
        use_format_defaults();
    if (format_ == static_cast<int>(RosVideoFormat::Mp4) && !mp4_)
        ImGui::TextDisabled("%s", kNoMp4);
    ImGui::SetNextItemWidth(field_w);
    ImGui::InputDouble("Length (s)", &seconds_field_, 0.0, 0.0, "%g");
    ImGui::SetNextItemWidth(field_w);
    ImGui::InputDouble("Frames/s", &fps_field_, 0.0, 0.0, "%g");
    ImGui::Checkbox("Half size", &half_size_);
    ImGui::End();
#else
    (void)p_open;
#endif
}

}   // namespace spectra::adapters::ros2
