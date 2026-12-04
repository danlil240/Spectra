// ExpressionSeries — implementation.  See expression_series.hpp for the rule.

#include "expression_series.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// resolve_expression_variable
// ---------------------------------------------------------------------------

std::optional<ResolvedVariable> resolve_expression_variable(
    const std::string&                                                 variable,
    const std::vector<std::string>&                                    topics,
    const std::function<bool(const std::string&, const std::string&)>& field_ok)
{
    if (variable.size() < 2 || variable[0] != '$')
        return std::nullopt;
    const std::string body = variable.substr(1);

    struct Candidate
    {
        const std::string* topic;
        size_t             prefix_len;
        std::string        field;
    };
    std::vector<Candidate> candidates;

    for (const auto& topic : topics)
    {
        if (topic.empty())
            continue;
        // The name may leave out the leading '/' of the topic.
        const std::string_view with_slash = topic;
        const std::string_view without    = topic[0] == '/' ? with_slash.substr(1) : with_slash;
        for (const std::string_view prefix : {with_slash, without})
        {
            if (prefix.empty() || body.size() <= prefix.size())
                continue;
            if (body.compare(0, prefix.size(), prefix) != 0)
                continue;
            const char sep = body[prefix.size()];
            if (sep != '.' && sep != '/')
                continue;
            std::string field = body.substr(prefix.size() + 1);
            std::replace(field.begin(), field.end(), '/', '.');
            if (field.empty())
                continue;
            candidates.push_back({&topic, prefix.size(), std::move(field)});
            break;   // the longer spelling of this topic matched
        }
    }

    std::stable_sort(candidates.begin(),
                     candidates.end(),
                     [](const Candidate& a, const Candidate& b)
                     { return a.prefix_len > b.prefix_len; });

    for (const auto& c : candidates)
    {
        if (!field_ok || field_ok(*c.topic, c.field))
            return ResolvedVariable{*c.topic, c.field};
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// ExpressionSeries
// ---------------------------------------------------------------------------

CompileResult ExpressionSeries::compile(const std::string& expression)
{
    CompileResult result = engine_.compile(expression);
    pending_.clear();
    held_.assign(result.ok ? engine_.variables().size() : 0,
                 std::numeric_limits<double>::quiet_NaN());
    seen_.assign(held_.size(), false);
    seen_count_ = 0;
    has_last_   = false;
    return result;
}

void ExpressionSeries::push(size_t var, double t, double value)
{
    if (var >= held_.size() || !std::isfinite(t) || !std::isfinite(value))
        return;
    pending_.push_back(Event{t, static_cast<uint32_t>(var), value});
}

void ExpressionSeries::reset()
{
    pending_.clear();
    engine_.reset_state();
    std::fill(held_.begin(), held_.end(), std::numeric_limits<double>::quiet_NaN());
    std::fill(seen_.begin(), seen_.end(), false);
    seen_count_ = 0;
    has_last_   = false;
}

void ExpressionSeries::evaluate_pending(std::vector<ExpressionPoint>& out)
{
    if (!engine_.is_compiled() || held_.empty() || pending_.empty())
    {
        pending_.clear();
        return;
    }

    // Time order; samples of one time keep the order they were queued in.
    std::stable_sort(pending_.begin(),
                     pending_.end(),
                     [](const Event& a, const Event& b) { return a.t < b.t; });

    size_t i = 0;
    while (i < pending_.size())
    {
        const double t       = pending_[i].t;
        bool         driving = false;
        size_t       j       = i;
        for (; j < pending_.size() && pending_[j].t == t; ++j)
        {
            const Event& e = pending_[j];
            held_[e.var]   = e.value;
            if (!seen_[e.var])
            {
                seen_[e.var] = true;
                ++seen_count_;
            }
            if (e.var == 0)
                driving = true;
        }
        i = j;

        if (!driving || seen_count_ < held_.size())
            continue;

        // The driving clock went backwards: what deriv / integ / lowpass
        // remember belongs to another run.
        if (has_last_ && t < last_t_)
            engine_.reset_state();
        last_t_   = t;
        has_last_ = true;

        const double value = engine_.evaluate_values(held_, t);
        if (std::isfinite(value))
            out.push_back(ExpressionPoint{t, value});
    }
    pending_.clear();
}

void ExpressionSeries::evaluate_series(std::span<const InputSeries>  inputs,
                                       std::vector<ExpressionPoint>& out)
{
    reset();
    if (!engine_.is_compiled() || inputs.size() < held_.size())
        return;

    size_t total = 0;
    for (size_t v = 0; v < held_.size(); ++v)
        total += std::min(inputs[v].t.size(), inputs[v].v.size());
    pending_.reserve(total);
    for (size_t v = 0; v < held_.size(); ++v)
    {
        const size_t n = std::min(inputs[v].t.size(), inputs[v].v.size());
        for (size_t k = 0; k < n; ++k)
            push(v, inputs[v].t[k], inputs[v].v[k]);
    }
    evaluate_pending(out);
}

}   // namespace spectra::adapters::ros2
