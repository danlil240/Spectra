#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

#include "core/utf8_path.hpp"

namespace spectra::detail
{

struct FfmpegCommandConfig
{
    std::string output_path;
    uint32_t    width   = 1280;
    uint32_t    height  = 720;
    float       fps     = 60.0f;
    std::string codec   = "libx264";   // the default gives way to what a .gif or .webm holds
    std::string pix_fmt = "yuv420p";
    int         crf     = -1;
};

// The ending of a file in lower case, with its dot.
inline std::string file_ending(const std::string& path)
{
    std::string ending = path_to_utf8(path_from_utf8(path).extension());
    std::transform(ending.begin(),
                   ending.end(),
                   ending.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    return ending;
}

// False with an error when the default codec has no place in a file of this name.
inline bool check_video_file_type(const FfmpegCommandConfig& config, std::string* error)
{
    if (config.codec != FfmpegCommandConfig{}.codec)
        return true;
    const std::string ending = file_ending(config.output_path);
    for (const char* known :
         {".mp4", ".m4v", ".mov", ".mkv", ".avi", ".flv", ".ts", ".webm", ".gif"})
        if (ending == known)
            return true;
    if (error != nullptr)
        *error = "The name of a video must end in .mp4, .mov, .mkv, .webm or .gif: "
                 + config.output_path;
    return false;
}

inline std::string shell_quote(std::string_view value)
{
    std::string quoted;
    quoted.reserve(value.size() + 2);
    quoted.push_back('\'');
    for (char ch : value)
    {
        if (ch == '\'')
        {
            quoted += "'\"'\"'";
        }
        else
        {
            quoted.push_back(ch);
        }
    }
    quoted.push_back('\'');
    return quoted;
}

// Quote one argument for a Windows command line (cmd.exe via _popen, then the
// MSVCRT argv parser): wrap in double quotes, escape embedded quotes as \" and
// double any backslashes that precede a quote or the closing quote.
inline std::string windows_quote(std::string_view value)
{
    std::string quoted;
    quoted.reserve(value.size() + 2);
    quoted.push_back('"');
    size_t backslashes = 0;
    for (char ch : value)
    {
        if (ch == '\\')
        {
            ++backslashes;
            continue;
        }
        if (ch == '"')
        {
            quoted.append(backslashes * 2 + 1, '\\');
            quoted.push_back('"');
        }
        else
        {
            quoted.append(backslashes, '\\');
            quoted.push_back(ch);
        }
        backslashes = 0;
    }
    quoted.append(backslashes * 2, '\\');
    quoted.push_back('"');
    return quoted;
}

// Quote an argument for the shell that popen() uses on this platform.
inline std::string platform_quote(std::string_view value)
{
#if defined(_WIN32)
    return windows_quote(value);
#else
    return shell_quote(value);
#endif
}

// Mode for the ffmpeg stdin pipe.  On Windows the pipe must be opened in binary
// mode, otherwise MSVCRT translates every 0x0A byte of raw RGBA data to CRLF.
inline constexpr const char* ffmpeg_pipe_mode()
{
#if defined(_WIN32)
    return "wb";
#else
    return "w";
#endif
}

inline bool ensure_ffmpeg_output_parent(const std::string& output_path, std::string* error)
{
    namespace fs = std::filesystem;

    const fs::path parent = path_from_utf8(output_path).parent_path();
    if (parent.empty())
    {
        return true;
    }

    std::error_code ec;
    fs::create_directories(parent, ec);
    if (!ec)
    {
        return true;
    }

    if (error != nullptr)
    {
        *error = "Failed to create output directory: " + path_to_utf8(parent);
    }
    return false;
}

// Pixel formats that store colour at half the width (and height) need even
// sizes: ffmpeg refuses an odd one.
inline bool needs_even_size(std::string_view pix_fmt)
{
    return pix_fmt.find("420") != std::string_view::npos
           || pix_fmt.find("422") != std::string_view::npos || pix_fmt.starts_with("nv");
}

inline std::string build_ffmpeg_command(const FfmpegCommandConfig& config)
{
    const std::string ending        = file_ending(config.output_path);
    const bool        default_codec = config.codec == FfmpegCommandConfig{}.codec;
    const bool        gif           = default_codec && ending == ".gif";
    const bool        webm          = default_codec && ending == ".webm";

    std::string filter;
    auto        add_filter = [&filter](const std::string& f)
    {
        if (!filter.empty())
            filter += ",";
        filter += f;
    };
    std::ostringstream encoder;
    if (gif)
    {
        // A picture is shown for a whole number of 10 ms, and viewers slow down
        // those shown for less than 20 ms.  Each picture has its own 256 colours.
        if (config.fps > 50.0f)
            add_filter("fps=50");
        add_filter("split[a][b];[a]palettegen=stats_mode=single[p];[b][p]paletteuse=new=1");
        encoder << " -c:v gif";
    }
    else
    {
        // The frames go in at their size; an odd last row or column is cut off.
        if ((config.width % 2 != 0 || config.height % 2 != 0) && needs_even_size(config.pix_fmt))
        {
            add_filter("crop=" + std::to_string(config.width & ~1u) + ":"
                       + std::to_string(config.height & ~1u) + ":0:0");
        }
        encoder << " -c:v " << platform_quote(webm ? "libvpx-vp9" : config.codec) << " -pix_fmt "
                << platform_quote(config.pix_fmt);
        // Players take BT.709 for a video without a tag, ffmpeg converts to BT.601.
        if ((config.pix_fmt.starts_with("yuv") && !config.pix_fmt.starts_with("yuvj"))
            || config.pix_fmt.starts_with("nv"))
        {
            add_filter("scale=out_color_matrix=bt709:out_range=tv");
            add_filter("setparams=color_primaries=bt709:color_trc=bt709");
            encoder << " -colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv";
        }
        if (config.crf >= 0)
            encoder << " -crf " << config.crf;
        else if (webm)
            encoder << " -crf 31";
        if (webm)
            encoder << " -b:v 0 -deadline good -cpu-used 4 -row-mt 1";
        if (ending == ".mp4" || ending == ".m4v" || ending == ".mov")
            encoder << " -movflags +faststart";   // plays in a browser before it is loaded
    }

    std::ostringstream cmd;
    cmd << "ffmpeg -y -hide_banner -loglevel error -nostats" << " -f rawvideo"
        << " -vcodec rawvideo" << " -pix_fmt rgba" << " -s " << config.width << "x" << config.height
        << " -r " << std::fixed << std::setprecision(6) << config.fps << " -i -";
    if (!filter.empty())
        cmd << " -vf " << platform_quote(filter);
    cmd << encoder.str() << " " << platform_quote(config.output_path);
    return cmd.str();
}

}   // namespace spectra::detail