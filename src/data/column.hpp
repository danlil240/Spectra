#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace spectra::data
{

/// A growing column of samples in fixed-size chunks.  An append never moves
/// existing samples, and dropping old ones frees whole chunks.
///
/// A chunk holds floats until it gets a value that a float cannot hold exactly;
/// then that chunk and the ones after it hold doubles.  Float data costs 4 bytes
/// per sample, and doubles keep their precision.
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
    /// Allocated bytes, unused capacity included.
    [[nodiscard]] std::size_t memory_bytes() const;
    /// True while any chunk holds doubles.
    [[nodiscard]] bool has_doubles() const;

    /// Number of samples erased from the front so far: sample i keeps the stream
    /// index first_index() + i when older samples go.  clear() starts over at 0.
    [[nodiscard]] std::uint64_t first_index() const { return first_index_; }

    [[nodiscard]] double operator[](std::size_t index) const
    {
        const std::size_t p     = index + front_offset_;
        const Chunk&      chunk = chunks_[shift_ >= 0 ? p >> shift_ : p / chunk_size_];
        const std::size_t k     = shift_ >= 0 ? p & (chunk_size_ - 1) : p % chunk_size_;
        return chunk.doubles.empty() ? static_cast<double>(chunk.floats[k]) : chunk.doubles[k];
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

    /// Up to @p count samples from @p offset, rounded to float.
    [[nodiscard]] std::vector<float> read_floats(std::size_t offset, std::size_t count) const;

    void push_back(float value);
    void push_back(double value);
    void append(std::span<const float> values);

    void clear();
    /// Removes the first @p count samples; returns how many were removed.
    std::size_t erase_front(std::size_t count);
    /// Moves the samples into chunks of another size.
    void set_chunk_size(std::size_t chunk_size);

   private:
    struct Chunk
    {
        std::vector<float>  floats;    // chunk_size_ values, or none
        std::vector<double> doubles;   // the same: one of the two is in use
    };

    Chunk& chunk_for_push();

    std::vector<Chunk> chunks_;
    std::size_t        chunk_size_;
    int                shift_;   // log2(chunk_size_), or -1 if it is no power of two
    std::size_t        size_         = 0;
    std::size_t        front_offset_ = 0;   // first sample's position in chunks_[0]
    std::uint64_t      first_index_  = 0;
};

}   // namespace spectra::data
