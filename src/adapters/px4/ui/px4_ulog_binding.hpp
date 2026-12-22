#pragma once

// Px4UlogBindingProvider — resolves the `ulog://` data bindings of a saved
// layout against the open flight log.
//
//   ulog://<topic>.<field path>            instance 0, e.g. ulog://vehicle_attitude.q[0]
//   ulog://<topic>/<multi_id>.<field path> that instance, e.g. ulog://sensor_gps/1.lat
//
// The series gets the samples Px4LogFields::read() returns
// (X = seconds as logged, no time-origin shift, no unit scaling).  An unknown
// topic or field leaves the series empty and comes back as an Unresolved
// result with the reason; the layout code shows it once.

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "ui/workspace/binding_resolver.hpp"

#include <functional>
#include <string>
#include <utility>

namespace spectra::px4
{

class Px4UlogBindingProvider final : public spectra::UlogBindingProvider
{
   public:
    // `source` returns the fields of the open log, not valid() when there is
    // none.  It is asked at every bind, so a reopened log is seen.
    using SourceFn = std::function<Px4LogFields()>;

    explicit Px4UlogBindingProvider(SourceFn source) : source_(std::move(source)) {}

    spectra::BindingResult bind_ulog(const std::string& topic,
                                     const std::string& field,
                                     spectra::Series&   series) override;

    // Splits "topic" or "topic/3" into {topic, multi_id}.  False when the
    // instance is not a number in 0..255 or the topic name is empty.
    static bool split_topic(const std::string& text, std::string& topic, uint8_t& multi_id);

   private:
    SourceFn source_;
};

}   // namespace spectra::px4

namespace spectra::adapters::px4
{
using namespace spectra::px4;
}
