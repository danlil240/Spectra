#pragma once

// Px4LogFields: the fields of one open PX4 ULog as the PX4 views read them.
// Over the generic field index (logs::ULogLogReader) it adds what is PX4
// specific: the instance an unqualified topic reads (px4_choose_instance()),
// derived signals such as vehicle_attitude.roll_deg (px4_derived.hpp) and
// user formulas (the pseudo topic kFormulaTopic, whose "field" is the formula).
//
// A non-owning view: the reader and the index must outlive it.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "adapters/px4/logs/px4_instances.hpp"
#include "adapters/px4/logs/px4_ulog.hpp"

namespace spectra::logs
{
class ULogLogReader;
}

namespace spectra::px4
{

struct EulerCache;

// What a topic tree lists: the topic keys ("name", "name[N]") and the field
// paths of one instance.  Implemented over a log (Px4LogFields).
class Px4TopicLister
{
   public:
    virtual ~Px4TopicLister()                                                 = default;
    virtual std::vector<std::string> available_topics() const                 = 0;
    virtual std::vector<std::string> topic_fields(const std::string& topic,
                                                  uint8_t            multi_id = 0) const = 0;
    // The samples of one field path of topic_fields() (for the field's hover text); false
    // when the lister cannot read samples.
    virtual bool field_samples(const std::string& /*topic*/,
                               uint8_t /*multi_id*/,
                               const std::string& /*path*/,
                               std::vector<double>& /*times*/,
                               std::vector<double>& /*values*/) const
    {
        return false;
    }
};

// The value PX4 logs in this field for "not known" or "no output", if it has one.
std::optional<double> px4_no_value(std::string_view topic, std::string_view path);

class Px4LogFields : public Px4TopicLister
{
   public:
    Px4LogFields() = default;
    Px4LogFields(const ULogReader* ulog, const logs::ULogLogReader* index)
        : ulog_(ulog), index_(index)
    {
    }
    // Over the parser the index reads (index.ulog()).
    explicit Px4LogFields(const logs::ULogLogReader& index);

    // A view that computes the Euler angles of each quaternion once, for reading
    // many derived signals in a row.  It holds them until it is destroyed.
    Px4LogFields with_euler_cache() const;

    bool valid() const;
    // The parsed log; only when valid().
    const ULogReader& reader() const { return *ulog_; }

    // Every topic key of the log, sorted: "name", and "name[N]" for the
    // instances other than 0 (see split_topic_key()).
    std::vector<std::string> available_topics() const override;

    // Field paths of one instance of `topic` ("roll", "q[0]", "pos.x"), then the
    // derived signals the log can supply for it.
    std::vector<std::string> topic_fields(const std::string& topic,
                                          uint8_t            multi_id = 0) const override;

    bool field_samples(const std::string&   topic,
                       uint8_t              multi_id,
                       const std::string&   path,
                       std::vector<double>& times,
                       std::vector<double>& values) const override
    {
        return read(topic, path, -1, multi_id, times, values);
    }

    // The instances of `topic` in the log, ordered by id.
    std::vector<Px4TopicInstance> topic_instances(const std::string& topic) const;
    // px4_choose_instance() over topic_instances(); 0 when there are none.
    uint8_t best_instance(const std::string& topic) const;

    // "name[3]" -> {"name", 3}; a plain name -> {name, 0}.
    static std::pair<std::string, uint8_t> split_topic_key(const std::string& key);
    // The inverse: "name" for instance 0, "name[N]" for the others.
    static std::string topic_key(const std::string& topic, uint8_t multi_id);

    // One field's samples (seconds as double), NaN where PX4 logged its value for "not
    // known" (a battery current of -1) or "no output" (65535).  A field that is not logged is
    // computed when it is a derived signal of the topic; topic kFormulaTopic
    // evaluates `field` as a formula.  False when it cannot be read.
    bool read(const std::string&   topic,
              const std::string&   field,
              int                  array_idx,
              uint8_t              multi_id,
              std::vector<double>& times,
              std::vector<double>& values) const;

    // Does the log hold this field (logged, a derived signal whose inputs are
    // logged, or a formula all of whose fields are)?
    bool has_field(const std::string& topic, uint8_t multi_id, const std::string& path) const;

    // A user formula over the log: false with `error` set when it does not
    // parse, a field is missing or no sample is valid.
    bool evaluate_formula_text(const std::string&   text,
                               std::vector<double>& times,
                               std::vector<double>& values,
                               std::string&         error) const;

   private:
    const ULogReader*          ulog_{nullptr};
    const logs::ULogLogReader* index_{nullptr};

    std::shared_ptr<EulerCache> euler_cache_;
};

}   // namespace spectra::px4
