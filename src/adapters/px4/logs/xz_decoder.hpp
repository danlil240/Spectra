#pragma once

// A small decoder for .xz data, as PX4 puts the texts of its events into a log
// (px4_events.hpp).  It reads what xz and Python's lzma write by default: one stream of any
// number of blocks, compressed with LZMA2 alone, with a CRC32, a CRC64 or no check.
// Other filters and checks are refused.
//
// The input is not trusted: every length is checked, and the memory used is that of the
// output so far, whatever size the data claims.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace spectra::px4
{

// Decompresses `in` into `out`.  On damaged, truncated or unsupported data, or when the output
// would be longer than `max_output`, returns false with the reason in `error`, and `out` is
// empty.
bool xz_decompress(std::span<const uint8_t> in,
                   size_t                   max_output,
                   std::vector<uint8_t>&    out,
                   std::string&             error);

}   // namespace spectra::px4
