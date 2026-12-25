#pragma once

// RosVideoRecording — a video of the window (RecordingSession fed with what is
// on screen, in real time), and the Record Video panel.  One per window.
//
// Threading: app thread.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace spectra
{
class RecordingSession;
}

namespace spectra::adapters::ros2
{

enum class RosVideoFormat
{
    Mp4,   // needs ffmpeg
    Gif,
    Png,   // a folder of numbered pictures
};

struct RosVideoOptions
{
    std::string    path{};   // empty = default_video_path(format)
    RosVideoFormat format{RosVideoFormat::Mp4};
    double         fps{30.0};
    double         seconds{10.0};
    bool           half_size{false};   // half the width and height of the window
};

// "<home>/spectra_2026-12-31_23-59-59.mp4" (.gif; a folder for pictures).
std::string default_video_path(RosVideoFormat format);
// `wanted` with the ending of the format, and with _2, _3 ... when there is such
// a file already: a recording starts at once, so it cannot ask.
std::string free_video_path(const std::string& wanted, RosVideoFormat format);
// The build has MP4 support and the ffmpeg program is in PATH.
bool mp4_available();

class RosVideoRecording
{
   public:
    struct Actions
    {
        // The size of the window's picture; false while there is none.
        std::function<bool(uint32_t& width, uint32_t& height)> size;
        // Copies what is on screen (RGBA).  The first one may take some calls.
        std::function<bool(uint8_t* rgba, uint32_t width, uint32_t height)> grab;
        // The recording ended by itself or by stop(): the file, or the error.
        std::function<void(bool ok, const std::string& text)> done;
    };
    explicit RosVideoRecording(Actions actions);
    ~RosVideoRecording();   // ends an active recording

    RosVideoRecording(const RosVideoRecording&)            = delete;
    RosVideoRecording& operator=(const RosVideoRecording&) = delete;

    bool start(const RosVideoOptions& options, std::string& error);
    // Keeps what was recorded so far.
    void stop();
    // Starts with what the panel says, or stops.
    void toggle();
    bool active() const;
    // Once per main-loop pass: records the frames due since the last one.
    void tick(double dt);

    uint32_t           frames() const;
    const std::string& path() const { return path_; }

    // The panel, inside an ImGui frame; a no-op without ImGui.
    void draw(bool* p_open);

   private:
    void finish();
    void use_format_defaults();
    bool grab_picture(uint32_t width, uint32_t height);

    Actions                           actions_;
    std::unique_ptr<RecordingSession> session_;
    std::string                       path_;
    double                            fps_{30.0};
    double                            due_s_{0.0};   // recorded time not yet turned into frames
    uint32_t                          width_{0};     // of the video
    uint32_t                          height_{0};
    // One grab serves every frame of a pass.
    std::vector<uint8_t> picture_;
    std::vector<uint8_t> full_picture_;   // before it is halved
    bool                 picture_fresh_{false};
    double               waited_s_{0.0};   // for the first picture
    uint32_t             shrink_{1};       // 2 = half size

    // Panel fields.
    char   path_buf_[512]{};
    int    format_{0};
    bool   mp4_{mp4_available()};
    double fps_field_{30.0};
    double seconds_field_{10.0};
    bool   half_size_{false};
};

}   // namespace spectra::adapters::ros2
