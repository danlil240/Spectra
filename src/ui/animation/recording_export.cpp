#include "ui/animation/recording_export.hpp"

#include <spectra/export.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string_view>

#include "core/utf8_path.hpp"
#include "io/ffmpeg_command.hpp"
#include "io/write_file.hpp"
#include "platform/sigpipe_guard.hpp"

// Windows does not expose POSIX popen/pclose; use the MSVC equivalents.
#if defined(_WIN32)
    #define popen  _popen
    #define pclose _pclose
#endif

namespace spectra
{

// ─── Wall clock helper ───────────────────────────────────────────────────────

static float get_wall_time()
{
    using Clock       = std::chrono::steady_clock;
    static auto start = Clock::now();
    auto        now   = Clock::now();
    return std::chrono::duration<float>(now - start).count();
}

// ─── RecordingSession ────────────────────────────────────────────────────────

RecordingSession::RecordingSession() = default;

RecordingSession::~RecordingSession()
{
    // Ensure cleanup
    std::lock_guard lock(mutex_);
    drop_gif();
#ifdef SPECTRA_USE_FFMPEG
    // Only close if we actually opened an MP4 pipe
    if (config_.format == RecordingFormat::MP4 && ffmpeg_pipe_ != nullptr)
    {
        const platform::SigpipeGuard guard;
        pclose(ffmpeg_pipe_);
        ffmpeg_pipe_ = nullptr;
    }
#endif
}

// ─── Session lifecycle ───────────────────────────────────────────────────────

bool RecordingSession::begin(const RecordingConfig& config, FrameRenderCallback render_cb)
{
    std::lock_guard lock(mutex_);

    if (state_ == RecordingState::Recording || state_ == RecordingState::Encoding)
    {
        set_error("Recording already in progress");
        return false;
    }

    config_    = config;
    render_cb_ = std::move(render_cb);
    error_.clear();
    current_frame_   = 0;
    start_wall_time_ = get_wall_time();

    if (!render_cb_)
    {
        set_error("No render callback provided");
        state_ = RecordingState::Failed;
        return false;
    }

    if (!validate_config())
    {
        state_ = RecordingState::Failed;
        return false;
    }

    // Compute total frames
    float duration = config_.end_time - config_.start_time;
    if (duration <= 0.0f)
    {
        set_error("Invalid time range (end <= start)");
        state_ = RecordingState::Failed;
        return false;
    }
    total_frames_ = static_cast<uint32_t>(std::ceil(duration * config_.fps));
    if (total_frames_ == 0)
        total_frames_ = 1;

    // Compute digit count for PNG filenames
    png_frame_digits_ = 1;
    uint32_t n        = total_frames_;
    while (n >= 10)
    {
        n /= 10;
        png_frame_digits_++;
    }
    if (png_frame_digits_ < 4)
        png_frame_digits_ = 4;

    // Allocate frame buffer
    frame_buffer_.resize(static_cast<size_t>(config_.width) * config_.height * 4, 0);
    last_png_.clear();

    state_ = RecordingState::Preparing;

    if (!prepare_output())
    {
        state_ = RecordingState::Failed;
        return false;
    }

    state_ = RecordingState::Recording;
    return true;
}

bool RecordingSession::advance()
{
    std::lock_guard lock(mutex_);

    if (state_ != RecordingState::Recording)
    {
        return false;
    }

    if (current_frame_ >= total_frames_)
    {
        return false;
    }

    // Compute time for this frame
    float t = frame_time(current_frame_);

    // Render the frame
    bool ok = render_cb_(current_frame_, t, frame_buffer_.data(), config_.width, config_.height);
    if (!ok)
    {
        set_error("Frame render callback failed at frame " + std::to_string(current_frame_));
        state_ = RecordingState::Failed;
        if (on_complete_)
            on_complete_(false);
        return false;
    }

    // Write frame to output
    switch (config_.format)
    {
        case RecordingFormat::PNG_Sequence:
            if (!write_png_frame())
            {
                state_ = RecordingState::Failed;
                if (on_complete_)
                    on_complete_(false);
                return false;
            }
            break;
        case RecordingFormat::GIF:
            if (!add_gif_frame())
            {
                state_ = RecordingState::Failed;
                if (on_complete_)
                    on_complete_(false);
                return false;
            }
            break;
        case RecordingFormat::MP4:
            if (!write_mp4_frame())
            {
                state_ = RecordingState::Failed;
                if (on_complete_)
                    on_complete_(false);
                return false;
            }
            break;
    }

    current_frame_++;
    update_progress();

    return current_frame_ < total_frames_;
}

bool RecordingSession::run_all()
{
    // Don't hold lock during the entire run — advance() locks per-frame
    while (true)
    {
        bool more = advance();
        {
            std::lock_guard lock(mutex_);
            if (state_ == RecordingState::Failed || state_ == RecordingState::Cancelled)
            {
                return false;
            }
        }
        if (!more)
            break;
    }
    return finish();
}

bool RecordingSession::finish()
{
    std::lock_guard lock(mutex_);

    if (state_ != RecordingState::Recording && state_ != RecordingState::Encoding)
    {
        // Already finished or never started
        return state_ == RecordingState::Finished;
    }

    state_ = RecordingState::Encoding;

    bool success = true;

    switch (config_.format)
    {
        case RecordingFormat::PNG_Sequence:
            // Nothing to finalize for PNG sequence
            break;
        case RecordingFormat::GIF:
            success = finish_gif();
            break;
        case RecordingFormat::MP4:
            success = finalize_mp4();
            break;
    }

    if (success)
    {
        state_ = RecordingState::Finished;
    }
    else
    {
        state_ = RecordingState::Failed;
    }

    if (on_complete_)
        on_complete_(success);
    return success;
}

void RecordingSession::cancel()
{
    std::lock_guard lock(mutex_);
    if (state_ == RecordingState::Recording || state_ == RecordingState::Encoding)
    {
        state_ = RecordingState::Cancelled;
        drop_gif();
#ifdef SPECTRA_USE_FFMPEG
        if (ffmpeg_pipe_)
        {
            const platform::SigpipeGuard guard;
            pclose(ffmpeg_pipe_);
            ffmpeg_pipe_ = nullptr;
        }
#endif
        if (on_complete_)
            on_complete_(false);
    }
}

// ─── State queries ───────────────────────────────────────────────────────────

RecordingState RecordingSession::state() const
{
    std::lock_guard lock(mutex_);
    return state_;
}

bool RecordingSession::is_active() const
{
    std::lock_guard lock(mutex_);
    return state_ == RecordingState::Recording || state_ == RecordingState::Encoding
           || state_ == RecordingState::Preparing;
}

bool RecordingSession::is_finished() const
{
    std::lock_guard lock(mutex_);
    return state_ == RecordingState::Finished;
}

RecordingProgress RecordingSession::progress() const
{
    std::lock_guard   lock(mutex_);
    RecordingProgress p;
    p.current_frame = current_frame_;
    p.total_frames  = total_frames_;
    p.percent =
        total_frames_ > 0
            ? (static_cast<float>(current_frame_) / static_cast<float>(total_frames_)) * 100.0f
            : 0.0f;
    p.elapsed_sec = get_wall_time() - start_wall_time_;
    if (current_frame_ > 0 && current_frame_ < total_frames_)
    {
        float per_frame           = p.elapsed_sec / static_cast<float>(current_frame_);
        p.estimated_remaining_sec = per_frame * static_cast<float>(total_frames_ - current_frame_);
    }
    p.cancelled = (state_ == RecordingState::Cancelled);
    return p;
}

std::string RecordingSession::error() const
{
    std::lock_guard lock(mutex_);
    return error_;
}

// ─── Frame data ──────────────────────────────────────────────────────────────

uint32_t RecordingSession::total_frames() const
{
    std::lock_guard lock(mutex_);
    return total_frames_;
}

uint32_t RecordingSession::current_frame() const
{
    std::lock_guard lock(mutex_);
    return current_frame_;
}

float RecordingSession::frame_time(uint32_t frame_index) const
{
    // Note: caller may or may not hold mutex_ — this is a pure computation
    if (config_.fps <= 0.0f)
        return config_.start_time;
    return config_.start_time + static_cast<float>(frame_index) / config_.fps;
}

// ─── Callbacks ───────────────────────────────────────────────────────────────

void RecordingSession::set_on_progress(ProgressCallback cb)
{
    std::lock_guard lock(mutex_);
    on_progress_ = std::move(cb);
}

void RecordingSession::set_on_complete(std::function<void(bool)> cb)
{
    std::lock_guard lock(mutex_);
    on_complete_ = std::move(cb);
}

// ─── GIF utilities (static) ──────────────────────────────────────────────────

namespace
{

// A colour and the number of pixels that have it.
struct ColorCount
{
    std::array<uint8_t, 3> rgb{};
    uint64_t               pixels = 0;
};

// Splits the colours at the median of their pixels, the box with the most pixels
// first, and returns the mean of each box.
std::vector<Color> median_cut_counts(std::vector<ColorCount> colors, uint32_t max_colors)
{
    struct Box
    {
        size_t   begin  = 0;
        size_t   end    = 0;
        uint64_t pixels = 0;
        int      axis   = 0;   // where the colours differ most
        int      range  = 0;   // and by how much
    };
    const auto make_box = [&colors](size_t begin, size_t end)
    {
        Box                    box{.begin = begin, .end = end};
        std::array<uint8_t, 3> low{255, 255, 255};
        std::array<uint8_t, 3> high{};
        for (size_t i = begin; i < end; ++i)
        {
            box.pixels += colors[i].pixels;
            for (size_t c = 0; c < 3; ++c)
            {
                low[c]  = std::min(low[c], colors[i].rgb[c]);
                high[c] = std::max(high[c], colors[i].rgb[c]);
            }
        }
        for (size_t c = 0; c < 3; ++c)
        {
            if (high[c] - low[c] > box.range)
            {
                box.range = high[c] - low[c];
                box.axis  = static_cast<int>(c);
            }
        }
        return box;
    };

    if (colors.empty() || max_colors == 0)
        return {};
    std::vector<Box> boxes{make_box(0, colors.size())};
    while (boxes.size() < max_colors)
    {
        Box* best = nullptr;
        for (Box& box : boxes)
            if (box.range > 0 && (!best || box.pixels > best->pixels))
                best = &box;
        if (!best)
            break;
        const Box  box  = *best;
        const auto axis = static_cast<size_t>(box.axis);
        std::sort(colors.begin() + static_cast<ptrdiff_t>(box.begin),
                  colors.begin() + static_cast<ptrdiff_t>(box.end),
                  [axis](const ColorCount& a, const ColorCount& b)
                  { return a.rgb[axis] < b.rgb[axis]; });
        size_t   middle = box.begin;
        uint64_t before = 0;
        while (middle < box.end - 1 && (middle == box.begin || before < box.pixels / 2))
            before += colors[middle++].pixels;
        *best = make_box(box.begin, middle);
        boxes.push_back(make_box(middle, box.end));
    }

    std::vector<Color> palette;
    palette.reserve(boxes.size());
    for (const Box& box : boxes)
    {
        std::array<double, 3> sum{};
        for (size_t i = box.begin; i < box.end; ++i)
            for (size_t c = 0; c < 3; ++c)
                sum[c] +=
                    static_cast<double>(colors[i].rgb[c]) * static_cast<double>(colors[i].pixels);
        const double n = 255.0 * static_cast<double>(box.pixels);
        palette.push_back({static_cast<float>(sum[0] / n),
                           static_cast<float>(sum[1] / n),
                           static_cast<float>(sum[2] / n),
                           1.0f});
    }
    return palette;
}

// Pictures of a window have few colours in long runs, so the work is done once
// per colour: 6 bits of each channel give the place in a table.
constexpr size_t kColorCells = size_t{1} << 18;

size_t color_cell(const uint8_t* rgb)
{
    return (size_t{rgb[0]} >> 2) << 12 | (size_t{rgb[1]} >> 2) << 6 | size_t{rgb[2]} >> 2;
}

std::vector<Color> picture_palette(const uint8_t* rgba, size_t pixels, uint32_t max_colors)
{
    struct Sum
    {
        std::array<uint64_t, 3> rgb{};
        uint64_t                pixels = 0;
    };
    std::vector<uint32_t> number(kColorCells, 0);   // of the sum, from 1
    std::vector<Sum>      sums;
    for (size_t i = 0; i < pixels;)
    {
        const uint8_t* p   = rgba + i * 4;
        size_t         run = 1;
        while (i + run < pixels && std::memcmp(p, p + run * 4, 3) == 0)
            ++run;
        uint32_t& n = number[color_cell(p)];
        if (n == 0)
        {
            sums.emplace_back();
            n = static_cast<uint32_t>(sums.size());
        }
        Sum& sum = sums[n - 1];
        for (size_t c = 0; c < 3; ++c)
            sum.rgb[c] += p[c] * uint64_t{run};
        sum.pixels += run;
        i += run;
    }
    std::vector<ColorCount> colors(sums.size());
    for (size_t i = 0; i < sums.size(); ++i)
    {
        colors[i].pixels = sums[i].pixels;
        for (size_t c = 0; c < 3; ++c)
            colors[i].rgb[c] = static_cast<uint8_t>(sums[i].rgb[c] / sums[i].pixels);
    }
    return median_cut_counts(std::move(colors), max_colors);
}

void put(std::string& out, std::initializer_list<int> bytes)
{
    for (const int b : bytes)
        out.push_back(static_cast<char>(b));
}

void put_u16(std::string& out, uint32_t v)
{
    put(out, {static_cast<int>(v & 0xFF), static_cast<int>((v >> 8) & 0xFF)});
}

// The LZW codes of a picture, in blocks of up to 255 bytes and the empty one at the end.
void put_lzw(std::string& out, const std::vector<uint8_t>& indexed, int min_code_size)
{
    const int clear_code = 1 << min_code_size;
    const int eoi_code   = clear_code + 1;
    int       code_size  = min_code_size + 1;

    std::string block;
    const auto  end_block = [&]()
    {
        out.push_back(static_cast<char>(block.size()));
        out += block;
        block.clear();
    };
    uint32_t   bit_buffer = 0;
    int        bit_count  = 0;
    const auto emit_code  = [&](int code)
    {
        bit_buffer |= static_cast<uint32_t>(code) << bit_count;
        for (bit_count += code_size; bit_count >= 8; bit_count -= 8)
        {
            block.push_back(static_cast<char>(bit_buffer & 0xFF));
            bit_buffer >>= 8;
            if (block.size() == 255)
                end_block();
        }
    };

    // Real GIF89a LZW compression with open-addressed 8192-slot hash table.
    constexpr uint32_t    kHashSize = 8192;
    constexpr uint32_t    kHashMask = kHashSize - 1;
    constexpr uint32_t    kEmptyKey = 0xFFFFFFFFu;
    std::vector<uint32_t> dict_keys(kHashSize, kEmptyKey);
    std::vector<uint16_t> dict_vals(kHashSize, 0);

    auto clear_dict = [&]()
    {
        std::fill(dict_keys.begin(), dict_keys.end(), kEmptyKey);
        code_size = min_code_size + 1;
    };

    auto find_or_insert = [&](int prefix, uint8_t suffix, int next_code_val) -> int
    {
        const uint32_t key  = (static_cast<uint32_t>(prefix) << 8) | suffix;
        uint32_t       slot = ((key * 2654435761u) >> 19) & kHashMask;
        while (dict_keys[slot] != kEmptyKey)
        {
            if (dict_keys[slot] == key)
                return static_cast<int>(dict_vals[slot]);
            slot = (slot + 1) & kHashMask;
        }
        if (next_code_val < 4096)
        {
            dict_keys[slot] = key;
            dict_vals[slot] = static_cast<uint16_t>(next_code_val);
        }
        return -1;
    };

    emit_code(clear_code);
    int next_code = eoi_code + 1;

    // A decoder adds each entry one code later, and the code size follows the decoder.
    auto count_entry = [&]()
    {
        if (++next_code > (1 << code_size) && code_size < 12)
            ++code_size;
    };

    if (!indexed.empty())
    {
        int prefix = indexed[0];
        for (size_t p = 1; p < indexed.size(); ++p)
        {
            const uint8_t suffix = indexed[p];
            const int     found  = find_or_insert(prefix, suffix, next_code);
            if (found >= 0)
            {
                prefix = found;
            }
            else
            {
                emit_code(prefix);
                if (next_code < 4096)
                {
                    count_entry();
                }
                else
                {
                    emit_code(clear_code);
                    clear_dict();
                    next_code = eoi_code + 1;
                }
                prefix = suffix;
            }
        }
        emit_code(prefix);
        count_entry();
    }

    emit_code(eoi_code);
    if (bit_count > 0)
        block.push_back(static_cast<char>(bit_buffer & 0xFF));
    if (!block.empty())
        end_block();
    put(out, {0});
}

}   // namespace

std::vector<Color> RecordingSession::median_cut(const uint8_t* rgba,
                                                size_t         pixel_count,
                                                uint32_t       max_colors)
{
    // Large pictures are sampled.
    const size_t            step = std::max<size_t>(1, pixel_count / 65536);
    std::vector<ColorCount> colors;
    colors.reserve((pixel_count + step - 1) / step);
    for (size_t i = 0; i < pixel_count; i += step)
        colors.push_back({{rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2]}, 1});
    return median_cut_counts(std::move(colors), max_colors);
}

uint8_t RecordingSession::nearest_palette_index(const std::vector<Color>& palette,
                                                uint8_t                   r,
                                                uint8_t                   g,
                                                uint8_t                   b)
{
    if (palette.empty())
        return 0;

    float fr = static_cast<float>(r) / 255.0f;
    float fg = static_cast<float>(g) / 255.0f;
    float fb = static_cast<float>(b) / 255.0f;

    uint8_t best      = 0;
    float   best_dist = 1e30f;
    for (size_t i = 0; i < palette.size(); ++i)
    {
        float dr   = fr - palette[i].r;
        float dg   = fg - palette[i].g;
        float db   = fb - palette[i].b;
        float dist = dr * dr + dg * dg + db * db;
        if (dist < best_dist)
        {
            best_dist = dist;
            best      = static_cast<uint8_t>(i);
        }
    }
    return best;
}

void RecordingSession::quantize_frame(const uint8_t*        rgba,
                                      uint32_t              width,
                                      uint32_t              height,
                                      uint32_t              max_colors,
                                      std::vector<uint8_t>& palette_out,
                                      std::vector<uint8_t>& indexed_out)
{
    size_t pixel_count = static_cast<size_t>(width) * height;

    // Subsample for palette computation (max 10000 pixels)
    std::vector<uint8_t> sample_rgba;
    const uint8_t*       palette_src         = rgba;
    size_t               palette_pixel_count = pixel_count;

    if (pixel_count > 10000)
    {
        size_t stride = pixel_count / 10000;
        sample_rgba.reserve(10000 * 4);
        for (size_t i = 0; i < pixel_count; i += stride)
        {
            sample_rgba.push_back(rgba[i * 4 + 0]);
            sample_rgba.push_back(rgba[i * 4 + 1]);
            sample_rgba.push_back(rgba[i * 4 + 2]);
            sample_rgba.push_back(rgba[i * 4 + 3]);
        }
        palette_src         = sample_rgba.data();
        palette_pixel_count = sample_rgba.size() / 4;
    }

    auto colors = median_cut(palette_src, palette_pixel_count, max_colors);

    // Build RGB palette output
    palette_out.resize(colors.size() * 3);
    for (size_t i = 0; i < colors.size(); ++i)
    {
        palette_out[i * 3 + 0] = static_cast<uint8_t>(colors[i].r * 255.0f);
        palette_out[i * 3 + 1] = static_cast<uint8_t>(colors[i].g * 255.0f);
        palette_out[i * 3 + 2] = static_cast<uint8_t>(colors[i].b * 255.0f);
    }

    // Map each pixel to nearest palette entry
    indexed_out.resize(pixel_count);
    for (size_t i = 0; i < pixel_count; ++i)
    {
        indexed_out[i] =
            nearest_palette_index(colors, rgba[i * 4 + 0], rgba[i * 4 + 1], rgba[i * 4 + 2]);
    }
}

// ─── Internal helpers ────────────────────────────────────────────────────────

bool RecordingSession::validate_config() const
{
    // Caller must hold mutex_
    if (config_.output_path.empty())
    {
        const_cast<RecordingSession*>(this)->set_error("Output path is empty");
        return false;
    }
    if (config_.width == 0 || config_.height == 0)
    {
        const_cast<RecordingSession*>(this)->set_error("Invalid dimensions");
        return false;
    }
    if (config_.fps <= 0.0f)
    {
        const_cast<RecordingSession*>(this)->set_error("Invalid FPS");
        return false;
    }
    if (config_.format == RecordingFormat::MP4)
    {
#ifndef SPECTRA_USE_FFMPEG
        const_cast<RecordingSession*>(this)->set_error(
            "MP4 export requires FFmpeg support, which is not enabled in this build. "
            "Export as animated GIF or PNG Sequence instead.");
        return false;
#endif
    }
    return true;
}

bool RecordingSession::prepare_output()
{
    // Caller must hold mutex_
    namespace fs = std::filesystem;

    switch (config_.format)
    {
        case RecordingFormat::PNG_Sequence:
        {
            // Create output directory
            std::error_code ec;
            fs::create_directories(config_.output_path, ec);
            if (ec)
            {
                set_error("Failed to create directory: " + config_.output_path);
                return false;
            }
            return true;
        }
        case RecordingFormat::GIF:
            return begin_gif();
        case RecordingFormat::MP4:
        {
#ifdef SPECTRA_USE_FFMPEG
            const detail::FfmpegCommandConfig ffmpeg_config{
                .output_path = config_.output_path,
                .width       = config_.width,
                .height      = config_.height,
                .fps         = config_.fps,
                .codec       = config_.codec,
                .pix_fmt     = config_.pix_fmt,
                .crf         = config_.crf,
            };
            std::string error;
            if (!detail::check_video_file_type(ffmpeg_config, &error)
                || !detail::ensure_ffmpeg_output_parent(config_.output_path, &error))
            {
                set_error(error);
                return false;
            }

            const std::string cmd = detail::build_ffmpeg_command(ffmpeg_config);
            ffmpeg_pipe_          = popen(cmd.c_str(), detail::ffmpeg_pipe_mode());
            if (!ffmpeg_pipe_)
            {
                set_error("Failed to open ffmpeg pipe");
                return false;
            }
            return true;
#else
            set_error("MP4 export requires FFmpeg support, which is not enabled in this build. "
                      "Export as animated GIF or PNG Sequence instead.");
            return false;
#endif
        }
    }
    return false;
}

bool RecordingSession::write_png_frame()
{
    // Caller must hold mutex_
    std::ostringstream filename;
    filename << config_.output_path << "/frame_" << std::setfill('0')
             << std::setw(static_cast<int>(png_frame_digits_)) << current_frame_ << ".png";

    if (!last_png_.empty() && frame_buffer_ == last_frame_)
    {
        std::error_code ec;
        std::filesystem::copy_file(last_png_,
                                   filename.str(),
                                   std::filesystem::copy_options::overwrite_existing,
                                   ec);
        if (!ec)
            return true;
    }

    if (!ImageExporter::write_png(filename.str(),
                                  frame_buffer_.data(),
                                  config_.width,
                                  config_.height))
    {
        set_error(io::write_error(filename.str(), frame_buffer_.size() / 8));
        return false;
    }
    last_png_   = filename.str();
    last_frame_ = frame_buffer_;
    return true;
}

// When a frame is shown first, in the 10 ms that a GIF counts in.  Rounded from the
// start of the recording, so that the picture lasts as long as what it shows.
uint32_t RecordingSession::gif_time_cs(uint32_t frame) const
{
    return static_cast<uint32_t>(std::lround(100.0 * frame / static_cast<double>(config_.fps)));
}

bool RecordingSession::begin_gif()
{
    // Caller must hold mutex_
    std::error_code ec;
    const auto      path = path_from_utf8(config_.output_path);
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    gif_waiting_ = false;
    gif_file_    = std::ofstream(path, std::ios::binary | std::ios::trunc);
    if (!gif_file_.is_open())
    {
        set_error(io::write_error(config_.output_path, 0));
        return false;
    }

    std::string out = "GIF89a";
    put_u16(out, config_.width);
    put_u16(out, config_.height);
    put(out, {0, 0, 0});   // no colours for all pictures, background, aspect
    put(out, {0x21, 0xFF, 0x0B});
    out += "NETSCAPE2.0";
    put(out, {0x03, 0x01, 0, 0, 0});   // repeats for ever
    gif_file_ << out;
    return true;
}

bool RecordingSession::add_gif_frame()
{
    // Caller must hold mutex_
    const uint32_t now_cs = gif_time_cs(current_frame_);
    if (gif_waiting_)
    {
        const uint32_t shown = now_cs - gif_shown_cs_;
        // The same picture again is shown longer (a delay has 16 bits).
        if (shown < 60000 && frame_buffer_ == last_frame_)
            return true;
        // Viewers slow down a picture of less than 20 ms: the new one takes its place.
        if (shown >= 2)
        {
            if (!write_gif_picture(shown))
                return false;
            gif_shown_cs_ = now_cs;
        }
    }
    else
    {
        gif_shown_cs_ = now_cs;
    }
    last_frame_  = frame_buffer_;
    gif_waiting_ = true;
    return true;
}

// Writes last_frame_ with its own colours.
bool RecordingSession::write_gif_picture(uint32_t delay_cs)
{
    // Caller must hold mutex_
    const uint32_t w      = config_.width;
    const uint32_t h      = config_.height;
    const size_t   pixels = static_cast<size_t>(w) * h;
    const uint8_t* rgba   = last_frame_.data();
    const auto     palette =
        picture_palette(rgba, pixels, std::clamp<uint32_t>(config_.gif_palette_size, 1, 256));
    constexpr uint16_t    kUnknown = 0xFFFF;
    std::vector<uint16_t> number(kColorCells, kUnknown);
    const auto            number_of = [&](const uint8_t* rgb)
    {
        uint16_t& n = number[color_cell(rgb)];
        if (n == kUnknown)
            n = nearest_palette_index(palette, rgb[0], rgb[1], rgb[2]);
        return static_cast<uint8_t>(n);
    };

    std::vector<uint8_t> indexed(pixels);
    if (config_.gif_dither)
    {
        // Floyd-Steinberg error diffusion
        std::vector<std::array<float, 3>> error(pixels);
        for (uint32_t y = 0; y < h; ++y)
        {
            for (uint32_t x = 0; x < w; ++x)
            {
                const size_t           i = static_cast<size_t>(y) * w + x;
                std::array<float, 3>   wanted{};
                std::array<uint8_t, 3> rgb{};
                for (size_t c = 0; c < 3; ++c)
                {
                    wanted[c] = std::clamp(rgba[i * 4 + c] + error[i][c], 0.0f, 255.0f);
                    rgb[c]    = static_cast<uint8_t>(wanted[c]);
                }
                indexed[i]                      = number_of(rgb.data());
                const Color&               used = palette[indexed[i]];
                const std::array<float, 3> off{wanted[0] - used.r * 255.0f,
                                               wanted[1] - used.g * 255.0f,
                                               wanted[2] - used.b * 255.0f};
                const auto                 pass_on = [&](size_t to, float weight)
                {
                    for (size_t c = 0; c < 3; ++c)
                        error[to][c] += off[c] * weight;
                };
                if (x + 1 < w)
                    pass_on(i + 1, 7.0f / 16.0f);
                if (y + 1 < h)
                {
                    if (x > 0)
                        pass_on(i + w - 1, 3.0f / 16.0f);
                    pass_on(i + w, 5.0f / 16.0f);
                    if (x + 1 < w)
                        pass_on(i + w + 1, 1.0f / 16.0f);
                }
            }
        }
    }
    else
    {
        for (size_t i = 0; i < pixels; ++i)
        {
            const uint8_t* p = rgba + i * 4;
            indexed[i] = i > 0 && std::memcmp(p, p - 4, 3) == 0 ? indexed[i - 1] : number_of(p);
        }
    }

    int bits = 1;   // the table has 2, 4, 8 ... 256 colours
    while ((size_t{1} << bits) < palette.size())
        ++bits;

    std::string out;
    put(out, {0x21, 0xF9, 0x04, 0});   // stays until the next one is drawn over it
    put_u16(out, delay_cs);
    put(out, {0, 0});
    put(out, {0x2C, 0, 0, 0, 0});   // at the upper left
    put_u16(out, w);
    put_u16(out, h);
    put(out, {0x80 | (bits - 1)});   // with its own colours
    for (const Color& c : palette)
        put(out,
            {static_cast<int>(std::lround(c.r * 255.0f)),
             static_cast<int>(std::lround(c.g * 255.0f)),
             static_cast<int>(std::lround(c.b * 255.0f))});
    out.append(3 * ((size_t{1} << bits) - palette.size()), '\0');
    const int min_code_size = std::max(2, bits);
    put(out, {min_code_size});
    put_lzw(out, indexed, min_code_size);

    gif_waiting_ = false;
    if (gif_file_.write(out.data(), static_cast<std::streamsize>(out.size())).flush())
        return true;
    set_error(io::write_error(config_.output_path, out.size()));
    drop_gif();
    return false;
}

bool RecordingSession::finish_gif()
{
    // Caller must hold mutex_
    if (!gif_waiting_)   // each frame leaves one
    {
        set_error("No frames to write");
        drop_gif();
        return false;
    }
    if (!write_gif_picture(std::max(2u, gif_time_cs(current_frame_) - gif_shown_cs_)))
        return false;
    gif_file_.put(0x3B);
    gif_file_.close();
    if (!gif_file_.fail())
        return true;
    set_error(io::write_error(config_.output_path, 1));
    return false;
}

// Removes a file that was not finished.
void RecordingSession::drop_gif()
{
    // Caller must hold mutex_
    if (!gif_file_.is_open())
        return;
    gif_file_.close();
    std::error_code ec;
    if (std::filesystem::is_regular_file(path_from_utf8(config_.output_path), ec))
        std::filesystem::remove(path_from_utf8(config_.output_path), ec);
}

bool RecordingSession::write_mp4_frame()
{
    // Caller must hold mutex_
#ifdef SPECTRA_USE_FFMPEG
    if (!ffmpeg_pipe_)
    {
        set_error("ffmpeg pipe not open");
        return false;
    }

    size_t frame_bytes = static_cast<size_t>(config_.width) * config_.height * 4;
    const platform::SigpipeGuard guard;   // ffmpeg may have ended
    size_t written = std::fwrite(frame_buffer_.data(), 1, frame_bytes, ffmpeg_pipe_);
    if (written != frame_bytes)
    {
        set_error("Failed to write frame to ffmpeg pipe");
        return false;
    }
    return true;
#else
    set_error("MP4 export requires FFmpeg support, which is not enabled in this build. "
              "Export as animated GIF or PNG Sequence instead.");
    return false;
#endif
}

bool RecordingSession::finalize_mp4()
{
    // Caller must hold mutex_
#ifdef SPECTRA_USE_FFMPEG
    if (ffmpeg_pipe_)
    {
        const platform::SigpipeGuard guard;
        int                          result = pclose(ffmpeg_pipe_);
        ffmpeg_pipe_                        = nullptr;
        if (result != 0)
        {
            set_error("ffmpeg exited with non-zero status");
            return false;
        }
    }
    return true;
#else
    return false;
#endif
}

void RecordingSession::update_progress()
{
    // Caller must hold mutex_
    if (on_progress_)
    {
        RecordingProgress p;
        p.current_frame = current_frame_;
        p.total_frames  = total_frames_;
        p.percent =
            total_frames_ > 0
                ? (static_cast<float>(current_frame_) / static_cast<float>(total_frames_)) * 100.0f
                : 0.0f;
        p.elapsed_sec = get_wall_time() - start_wall_time_;
        if (current_frame_ > 0 && current_frame_ < total_frames_)
        {
            float per_frame = p.elapsed_sec / static_cast<float>(current_frame_);
            p.estimated_remaining_sec =
                per_frame * static_cast<float>(total_frames_ - current_frame_);
        }
        p.cancelled = false;
        on_progress_(p);
    }
}

void RecordingSession::set_error(const std::string& msg)
{
    // Caller must hold mutex_
    error_ = msg;
}

}   // namespace spectra
