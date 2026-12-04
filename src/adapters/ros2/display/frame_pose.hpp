#pragma once

#include <cstdint>
#include <string>

#include <spectra/math3d.hpp>

namespace spectra::adapters::ros2
{

class TfBuffer;

// The pose of a message's frame in the fixed frame, resolved at the message's
// stamp and then kept: the TF cache holds a few seconds of history, while a
// latched map or the last scan of a stopped sensor stays on screen for longer.
//
// Not thread safe; the owner guards it together with the message.
class FramePose
{
   public:
    // A pose taken this far from the stamp or farther is reported as
    // approximate.
    static constexpr uint64_t kToleranceNs = 100'000'000;

    // Looks the pose up where needed; cheap once it is exact.  `stamp_ns` 0 asks
    // for the latest transform on every call.  Until TF covers the stamp, the
    // sample nearest to it is used and replaced as better ones arrive.  A new
    // fixed frame, message frame or stamp starts over.  Returns valid().
    bool resolve(const TfBuffer*    tf_buffer,
                 const std::string& fixed_frame,
                 const std::string& frame_id,
                 uint64_t           stamp_ns);
    void reset() { *this = FramePose{}; }

    bool                      valid() const { return valid_; }
    const spectra::Transform& transform() const { return transform_; }

    uint64_t time_error_ns() const { return time_error_ns_; }
    bool     approximate() const { return valid_ && time_error_ns_ >= kToleranceNs; }

    // Empty when all is well; otherwise what to show the user: a failed lookup
    // or an approximate pose.
    std::string problem() const;

   private:
    std::string        fixed_frame_;
    std::string        frame_id_;
    uint64_t           stamp_ns_{0};
    bool               started_{false};
    bool               valid_{false};
    bool               final_{false};
    uint64_t           time_error_ns_{0};
    spectra::Transform transform_{};
    std::string        error_;
};

}   // namespace spectra::adapters::ros2
