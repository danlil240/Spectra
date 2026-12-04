#include "display/frame_pose.hpp"

#include <format>

#include "tf/tf_buffer.hpp"

namespace spectra::adapters::ros2
{

bool FramePose::resolve(const TfBuffer*    tf_buffer,
                        const std::string& fixed_frame,
                        const std::string& frame_id,
                        uint64_t           stamp_ns)
{
    if (!started_ || stamp_ns_ != stamp_ns || fixed_frame_ != fixed_frame || frame_id_ != frame_id)
    {
        reset();
        started_     = true;
        fixed_frame_ = fixed_frame;
        frame_id_    = frame_id;
        stamp_ns_    = stamp_ns;
    }
    if (final_)
        return true;

    if (tf_buffer == nullptr || fixed_frame.empty() || frame_id.empty() || frame_id == fixed_frame)
    {
        valid_ = true;
        final_ = tf_buffer != nullptr;
        return true;
    }

    NearestTransform found = tf_buffer->lookup_nearest(fixed_frame, frame_id, stamp_ns);
    if (!found.ok)
    {
        // A pose found earlier stays: TF was cleared or a frame went away.
        error_ = std::move(found.error);
        return valid_;
    }

    error_.clear();
    if (stamp_ns == 0)
    {
        valid_     = true;
        transform_ = found.transform;
        return true;
    }
    // History may have been pruned since the last call: keep the better pose.
    if (!valid_ || found.time_error_ns <= time_error_ns_)
    {
        valid_         = true;
        transform_     = found.transform;
        time_error_ns_ = found.time_error_ns;
    }
    final_ = found.time_error_ns == 0 || !found.can_improve;
    return true;
}

std::string FramePose::problem() const
{
    if (!error_.empty())
        return "No transform from " + frame_id_ + " to " + fixed_frame_ + ": " + error_;
    if (approximate())
        return std::format("Transform from {} to {} is {:.1f} s away from the message stamp",
                           frame_id_,
                           fixed_frame_,
                           static_cast<double>(time_error_ns_) * 1e-9);
    return {};
}

}   // namespace spectra::adapters::ros2
