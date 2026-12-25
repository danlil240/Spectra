#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <spectra/series.hpp>
#include <string>
#include <vector>

namespace spectra
{

/// A line series backed by chunked storage and optional level-of-detail cache.
///
/// For long series and streams, which stay in memory as a whole:
///   - Raw samples read from a binary file (load_binary())
///   - Efficient streaming append without reallocation
///   - Multi-resolution rendering via an LoD decimation pyramid
///   - Rolling-window memory budgets for long-running streams
///   - Timestamps that stay exact however long the stream runs
///
/// The renderer and the vector exports read only the samples in view, reduced
/// to their minima and maxima where there are more than can be told apart.
///
/// Samples are stored relative to x_offset() / y_offset(), as floats; samples
/// from the double-precision append() that a float cannot hold exactly are
/// stored as doubles (8 bytes instead of 4, from that chunk on).
class ChunkedLineSeries : public Series
{
   public:
    ChunkedLineSeries();
    ~ChunkedLineSeries() override;

    // Non-copyable, non-movable (Series base has std::atomic<bool>).
    // Managed by pointer/unique_ptr; pimpl hides heavy state.
    ChunkedLineSeries(const ChunkedLineSeries&)            = delete;
    ChunkedLineSeries& operator=(const ChunkedLineSeries&) = delete;
    ChunkedLineSeries(ChunkedLineSeries&&)                 = delete;
    ChunkedLineSeries& operator=(ChunkedLineSeries&&)      = delete;

    // ── Data ingestion ──

    /// Set data from contiguous spans (copies into chunked storage).  The
    /// values are relative to x_offset() / y_offset() if the program set them;
    /// an offset picked by a double-precision append() is dropped.
    ChunkedLineSeries& set_data(std::span<const float> x, std::span<const float> y);

    /// Load interleaved [x0,y0,x1,y1,...] float data from a binary file.
    /// `offset_bytes` is the byte offset into the file where data begins.
    /// `count` is the number of (x,y) pairs to load (0 = all available).  The
    /// samples are copied, the file is not needed afterwards.  Throws
    /// std::runtime_error if it cannot be opened; without any sample at the
    /// offset the series stays as it is and the log says so.
    ChunkedLineSeries& load_binary(const std::string& path,
                                   std::size_t        offset_bytes = 0,
                                   std::size_t        count        = 0);

    /// Load from separate x and y columns in a binary file (column-major layout).
    /// Each column is `count` contiguous floats starting at the given byte offset;
    /// 0 = all: up to the start of the other column and to the end of the file.
    /// Otherwise like load_binary().
    ChunkedLineSeries& load_binary_columns(const std::string& path,
                                           std::size_t        x_offset_bytes,
                                           std::size_t        y_offset_bytes,
                                           std::size_t        count);

    /// Append a single point (streaming).  A double-precision call
    /// (Series::append(double, double)) is stored relative to the offsets;
    /// the first one into an empty series picks them, as in a LineSeries.
    using Series::append;
    void append(float x, float y) override;

    /// Append a batch of points.  Floats are relative to the offsets; doubles are
    /// absolute, as in append(double, double).  Here and in set_data(), values
    /// without a partner in the other span are left out.
    void append_batch(std::span<const float> x, std::span<const float> y);
    void append_batch(std::span<const double> x, std::span<const double> y);

    /// Remove all points with x < x_threshold (assumes x sorted ascending).
    /// Returns the number of points removed.
    using Series::erase_before;
    std::size_t erase_before(float x_threshold) override;

    /// Remove all points with x > x_threshold (assumes x sorted ascending).
    using Series::erase_after;
    std::size_t erase_after(float x_threshold) override;

    /// Drop the oldest points until at most max_points remain.
    std::size_t trim_to_max_points(std::size_t max_points) override;

    /// Thread-safe commit override (see Series::set_thread_safe()).
    bool commit_pending() override;

    // ── Configuration ──

    /// Enable/disable the level-of-detail cache: minima and maxima of buckets of
    /// samples, kept up to date as points are appended.  It makes drawing long
    /// series fast, does not change what is drawn and takes about a quarter more
    /// memory.  On by default.
    ChunkedLineSeries& enable_lod(bool enable);
    [[nodiscard]] bool lod_enabled() const;

    /// Set a memory budget for streaming mode.  When the total data exceeds
    /// this budget, the oldest chunks are dropped.  0 = unlimited (default).
    /// The chunks are at most 1/16 of it, unless set_chunk_size() chose a size;
    /// the last chunk always stays.
    /// Chunks of doubles take twice the bytes, so half as many points fit.
    ChunkedLineSeries&        set_memory_budget(std::size_t bytes);
    [[nodiscard]] std::size_t memory_budget() const;

    /// Set the chunk size (number of points per chunk; 0 = the default, 1048576).
    /// With the default a small memory budget makes the chunks smaller than this.
    ChunkedLineSeries&        set_chunk_size(std::size_t size);
    [[nodiscard]] std::size_t chunk_size() const;

    /// Line width.
    ChunkedLineSeries&  width(float w);
    [[nodiscard]] float width() const;

    // ── Data access ──

    /// Total number of data points.
    [[nodiscard]] std::size_t point_count() const;

    /// Estimated memory consumption in bytes (x + y chunked arrays).
    [[nodiscard]] std::size_t memory_bytes() const override;

    /// Read a range of stored values into a vector, rounded to float (see x_at()
    /// for the exact values).
    [[nodiscard]] std::vector<float> x_range(std::size_t offset, std::size_t count) const;
    [[nodiscard]] std::vector<float> y_range(std::size_t offset, std::size_t count) const;

    /// Stored value of point @p index (< point_count()) in full precision;
    /// add x_offset() / y_offset() for the absolute value.
    [[nodiscard]] double x_at(std::size_t index) const;
    [[nodiscard]] double y_at(std::size_t index) const;

    /// True while the x values never go down and none is NaN.
    [[nodiscard]] bool x_is_sorted() const;

    /// First point with a stored x >= @p x, or point_count() (x sorted).
    [[nodiscard]] std::size_t lower_index(double x) const;

    /// Full-data bounds over finite samples, in stored (un-offset) coordinates.
    /// Each axis is summarised independently; non-finite values are skipped.
    struct DataBounds
    {
        bool   has_x          = false;   // at least one finite x
        bool   has_y          = false;   // at least one finite y
        double x_min          = 0.0;
        double x_max          = 0.0;
        double y_min          = 0.0;
        double y_max          = 0.0;
        bool   has_x_positive = false;   // at least one finite x with x + x_offset() > 0
        bool   has_y_positive = false;   // at least one finite y with y + y_offset() > 0
        double x_min_positive = 0.0;     // the smallest of these x (stored value)
        double y_min_positive = 0.0;     // the smallest of these y (stored value)
    };

    /// Cached full-data bounds.  Appending and erasing old points reads only
    /// the points at the two ends again.
    [[nodiscard]] DataBounds data_bounds() const;

    /// The stored values of one storage chunk, without a copy: floats() or
    /// doubles() has them, the other is empty.
    using ChunkView = SampleChunk;

    /// x and y share the same chunk layout, so x_chunk(i)[k] pairs with
    /// y_chunk(i)[k].
    [[nodiscard]] std::size_t storage_chunk_count() const;
    [[nodiscard]] ChunkView   x_chunk(std::size_t index) const;
    [[nodiscard]] ChunkView   y_chunk(std::size_t index) const;

    /// True while some points are stored as doubles.
    [[nodiscard]] bool has_doubles() const;

    /// Points that show the series between the absolute x values @p x_min and
    /// @p x_max: all of them, or the minimum and maximum of each bucket of points
    /// if there are more than @p max_points.  The nearest point on either side is
    /// included, so a line reaches the edges.  Unsorted x: the whole series.
    [[nodiscard]] std::vector<std::size_t> visible_points(double      x_min,
                                                          double      x_max,
                                                          std::size_t max_points) const;

    /// Query visible data for the given range of stored x, returning at most
    /// `max_points` (but at least the minimum and maximum) rounded to float.
    struct VisibleData
    {
        std::vector<float> x;
        std::vector<float> y;
        std::size_t        lod_level = 0;   // 0 = full resolution
    };

    /// Statistics for the last visible_data() call.
    struct QueryStats
    {
        std::size_t lod_level_used  = 0;
        std::size_t points_returned = 0;
        std::size_t points_in_range = 0;
        bool        cache_hit       = false;
    };

    /// Pass as max_points to visible_data() to use the configured max_visible_points().
    static constexpr std::size_t USE_MAX_VISIBLE_POINTS = static_cast<std::size_t>(-1);

    [[nodiscard]] VisibleData visible_data(float       x_min,
                                           float       x_max,
                                           std::size_t max_points = USE_MAX_VISIBLE_POINTS) const;

    /// Control quality vs speed: maximum visible points used by visible_data().
    /// Default is 65536. Passing max_points to visible_data() overrides this.
    ChunkedLineSeries&        set_max_visible_points(std::size_t n);
    [[nodiscard]] std::size_t max_visible_points() const;

    /// Has no effect: nothing is loaded ahead.  Only kept, and saved with a
    /// figure, for the programs and files that have it.
    ChunkedLineSeries&  set_prefetch_margin(float fraction);
    [[nodiscard]] float prefetch_margin() const;

    /// Returns stats populated by the most recent visible_data() call.
    [[nodiscard]] QueryStats last_query_stats() const;

    // ── Fluent setters (return correct type) ──

    using Series::color;
    using Series::label;
    using Series::line_style;
    using Series::marker_size;
    using Series::marker_style;
    using Series::opacity;

    ChunkedLineSeries& label(const std::string& lbl)
    {
        Series::label(lbl);
        return *this;
    }
    ChunkedLineSeries& color(const Color& c)
    {
        Series::color(c);
        return *this;
    }
    ChunkedLineSeries& line_style(LineStyle s)
    {
        Series::line_style(s);
        return *this;
    }
    ChunkedLineSeries& marker_style(MarkerStyle s)
    {
        Series::marker_style(s);
        return *this;
    }
    ChunkedLineSeries& marker_size(float s)
    {
        Series::marker_size(s);
        return *this;
    }
    ChunkedLineSeries& opacity(float o)
    {
        Series::opacity(o);
        return *this;
    }
    ChunkedLineSeries& format(std::string_view fmt);

   protected:
    void        append_f64(double x, double y) override;
    std::size_t erase_before_f64(double x_threshold) override;
    std::size_t erase_after_f64(double x_threshold) override;

   private:
    friend struct detail::StoredSamples;

    void        data_replaced();
    void        data_appended();
    void        enforce_memory_budget();
    std::size_t erased(std::size_t count);
    double      shown_width(std::size_t first, std::size_t end) const;

    struct Impl;
    mutable std::unique_ptr<Impl> impl_;
};

}   // namespace spectra
