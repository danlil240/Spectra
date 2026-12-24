#pragma once

// Instances (multi_id) of a multi-instance ULog topic, and the default label
// of a PX4 log field.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace spectra::px4
{

// One instance (multi_id) of a ULog topic as seen in the log.
struct Px4TopicInstance
{
    uint8_t multi_id{0};
    size_t  messages{0};
    // Share of samples whose `connected` field is set, in [0, 1]; negative when
    // the topic has no such field (only battery_status is asked).
    double connected_fraction{-1.0};
    // Samples of estimator_selector_status that name this instance as the one in use
    // (only the estimator_* topics are asked).
    size_t selected{0};
};

// The instance an unqualified reference to `topic` should read (auto-plot and
// presets that do not name one).  battery_status: an instance that is
// connected for most of its samples, if the field exists (an unconnected
// battery reads ~0 V).  An estimator topic: the instance PX4 flew on for most of the
// log, when the log says so.  Every other topic: the one with the most messages.  Ties go to the
// lowest id; 0 when `instances` is empty.
uint8_t px4_choose_instance(const std::string& topic, std::span<const Px4TopicInstance> instances);

// Default series label of a field: "topic.path", or "topic[N].path" for an
// instance other than 0.
std::string px4_default_field_label(const std::string& topic,
                                    const std::string& field_path,
                                    uint8_t            multi_id);

}   // namespace spectra::px4
