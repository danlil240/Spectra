#include "value_limits.hpp"

#include <spectra/chunked_series.hpp>

namespace spectra
{

bool checks_limits(const Series& s)
{
    return s.value_limits().any() && takes_limits(s);
}

bool takes_limits(const Series& s)
{
    return !s.is_reference_line()
           && (dynamic_cast<const LineSeries*>(&s) || dynamic_cast<const ScatterSeries*>(&s)
               || dynamic_cast<const ChunkedLineSeries*>(&s));
}

}   // namespace spectra
