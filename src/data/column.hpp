#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>
#include <vector>

namespace spectra::data
{

/// True when a float holds @p v exactly (or it is NaN).
inline bool fits_float(double v)
{
    return std::isnan(v) || static_cast<double>(static_cast<float>(v)) == v;
}

/// A growing column of samples in chunks of a fixed size.  An append never moves
/// the samples of a full chunk, and dropping old ones frees whole chunks.
///
/// A chunk holds floats until it gets a value that a float cannot hold exactly;
/// then that chunk and the ones after it hold doubles.  Float data costs 4 bytes
/// per sample, and doubles keep their precision.
///
/// A copy shares the chunks, so it costs next to nothing; the first change to a
/// shared chunk copies that chunk.  Another thread may read a copy while the
/// column changes.  Destroy the copy on the column's thread, once that thread is
/// done with it (joined, or told so): the column only looks whether a chunk is
/// shared, it does not lock.
class Column
{
   public:
    static constexpr std::size_t DEFAULT_CHUNK_SIZE = std::size_t{1} << 20;

    explicit Column(std::size_t chunk_size = DEFAULT_CHUNK_SIZE);

    [[nodiscard]] std::size_t size() const { return size_; }
    [[nodiscard]] bool        empty() const { return size_ == 0; }

    /// Samples per chunk.
    [[nodiscard]] std::size_t chunk_size() const { return chunk_size_; }
    [[nodiscard]] std::size_t chunk_count() const { return chunks_.size(); }
    /// Allocated bytes, unused capacity included.  The first chunk grows with its
    /// samples, so a short column stays small; the others are allocated whole.
    [[nodiscard]] std::size_t memory_bytes() const;
    /// True while any chunk holds doubles.
    [[nodiscard]] bool has_doubles() const;
    /// False while there are only gaps: no sample yet, or NaN and infinities.
    [[nodiscard]] bool has_values() const { return has_values_; }

    /// Number of samples erased from the front so far: sample i keeps the stream
    /// index first_index() + i when older samples go.  clear() starts over at 0.
    [[nodiscard]] std::uint64_t first_index() const { return first_index_; }

    [[nodiscard]] double operator[](std::size_t index) const
    {
        const std::size_t p     = index + front_offset_;
        const Chunk&      chunk = *chunks_[shift_ >= 0 ? p >> shift_ : p / chunk_size_];
        const std::size_t k     = shift_ >= 0 ? p & (chunk_size_ - 1) : p % chunk_size_;
        return chunk.is_double ? chunk.doubles[k] : static_cast<double>(chunk.floats[k]);
    }

    /// Samples of chunk @p index: one of the two spans holds them.
    struct ChunkSpan
    {
        std::span<const float>  floats;
        std::span<const double> doubles;
    };
    [[nodiscard]] ChunkSpan chunk(std::size_t index) const;
    /// Samples in the first chunk (fewer than chunk_size() after erase_front()).
    [[nodiscard]] std::size_t front_chunk_count() const;

    /// Calls f(std::span<const float> or std::span<const double>, index of its
    /// first sample) for the runs that make up samples [begin, end).
    template <typename F>
    void for_each_run(std::size_t begin, std::size_t end, F&& f) const
    {
        end = std::min(end, size_);
        while (begin < end)
        {
            const std::size_t p = begin + front_offset_;
            const std::size_t k = p % chunk_size_;
            const std::size_t n = std::min(chunk_size_ - k, end - begin);
            const Chunk&      c = *chunks_[p / chunk_size_];
            if (c.is_double)
                f(std::span<const double>(c.doubles).subspan(k, n), begin);
            else
                f(std::span<const float>(c.floats).subspan(k, n), begin);
            begin += n;
        }
    }

    /// Up to @p count samples from @p offset, rounded to float.
    [[nodiscard]] std::vector<float> read_floats(std::size_t offset, std::size_t count) const;

    void push_back(float value);
    void push_back(double value);
    void append(std::span<const float> values);
    void append(std::span<const double> values);

    /// Replaces all samples, as clear() and append(). @p values may be samples of
    /// this column.  They go into the memory that is there, instead of giving the
    /// chunks back and asking for new ones: that would cost more than the copy.
    void assign(std::span<const float> values);
    /// The new samples are values[i] - origin.
    void assign(std::span<const double> values, double origin = 0.0);

    /// Replaces sample @p index.
    void set(std::size_t index, double value);

    void clear();
    /// Removes the first @p count samples; returns how many were removed.
    std::size_t erase_front(std::size_t count);
    /// Removes the last @p count samples; returns how many were removed.
    std::size_t erase_back(std::size_t count);
    /// Moves the samples into chunks of another size.
    void set_chunk_size(std::size_t chunk_size);
    /// Moves the samples so that the first chunk starts with the first one.
    void align_front();

   private:
    struct Chunk
    {
        std::vector<float>  floats;    // the samples so far, or
        std::vector<double> doubles;   // the same when is_double
        bool                is_double = false;
    };

    // The chunk at @p index, not shared with a copy any more.
    Chunk& own(std::size_t index);
    Chunk& chunk_for_push(bool doubles);
    template <typename T>
    void        grow(std::vector<T>& values, std::size_t count) const;
    static void to_doubles(Chunk& chunk);
    static void fill(Chunk& chunk, std::span<const float> values);
    static void fill(Chunk& chunk, std::span<const double> values, double origin, bool doubles);
    template <typename T, typename F>
    void refill(std::span<const T> values, F&& fill_chunk);
    template <typename T>
    static const std::vector<T>& samples_of(const Chunk& chunk)
    {
        if constexpr (std::is_same_v<T, float>)
            return chunk.floats;
        else
            return chunk.doubles;
    }
    void rebuild(std::size_t chunk_size);

    std::vector<std::shared_ptr<Chunk>> chunks_;
    std::size_t                         chunk_size_;
    int           shift_;   // log2(chunk_size_), or -1 if it is no power of two
    std::size_t   size_         = 0;
    std::size_t   front_offset_ = 0;   // first sample's position in chunks_[0]
    std::uint64_t first_index_  = 0;
    bool          has_values_   = false;
};

}   // namespace spectra::data
