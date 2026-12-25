#include <spectra/export.hpp>

#include "io/ffmpeg_command.hpp"

// Windows does not expose POSIX popen/pclose; use the MSVC equivalents.
#if defined(_WIN32)
    #define popen  _popen
    #define pclose _pclose
#endif

#ifdef SPECTRA_USE_FFMPEG

    #include <cstdio>
    #include <stdexcept>

    #include "platform/sigpipe_guard.hpp"

namespace spectra
{

VideoExporter::VideoExporter(const Config& config) : config_(config)
{
    const detail::FfmpegCommandConfig ffmpeg_config{
        .output_path = config_.output_path,
        .width       = config_.width,
        .height      = config_.height,
        .fps         = config_.fps,
        .codec       = config_.codec,
        .pix_fmt     = config_.pix_fmt,
    };
    std::string error;
    if (!detail::check_video_file_type(ffmpeg_config, &error)
        || !detail::ensure_ffmpeg_output_parent(config_.output_path, &error))
    {
        throw std::runtime_error(error);
    }

    const std::string cmd = detail::build_ffmpeg_command(ffmpeg_config);
    pipe_                 = popen(cmd.c_str(), detail::ffmpeg_pipe_mode());
    failed_               = pipe_ == nullptr;
}

VideoExporter::~VideoExporter()
{
    finish();
}

bool VideoExporter::write_frame(const uint8_t* rgba_data)
{
    if (!pipe_ || !rgba_data)
    {
        return false;
    }

    size_t frame_bytes =
        static_cast<size_t>(config_.width) * static_cast<size_t>(config_.height) * 4;
    size_t written = 0;
    {
        platform::SigpipeGuard guard;
        written = std::fwrite(rgba_data, 1, frame_bytes, pipe_);
    }
    if (written == frame_bytes)
    {
        return true;
    }
    failed_ = true;
    finish();
    return false;
}

bool VideoExporter::finish()
{
    if (pipe_)
    {
        platform::SigpipeGuard guard;   // pclose() writes what is still buffered
        if (pclose(pipe_) != 0)
        {
            failed_ = true;
        }
        pipe_ = nullptr;
    }
    return !failed_;
}

}   // namespace spectra

#endif   // SPECTRA_USE_FFMPEG
