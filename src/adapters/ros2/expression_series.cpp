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
    history_.assign(held_.size(), {});
    has_last_ = false;
    in_line_  = false;
    return result;
}

// Append a sample of a held variable.  Samples at or after `t` are superseded: the
// variable's clock restarted, or the message was sent twice.
void ExpressionSeries::hold(size_t var, double t, double value)
{
    auto& h = history_[var];
    while (!h.empty() && h.back().t >= t)
        h.pop_back();
    h.push_back(Sample{t, value});
    while (h.size() > 1 && h[1].t < t - kMaxSkewSeconds)
        h.pop_front();
}

// The value of a variable for a driving sample at `t`; false when it has none yet.
bool ExpressionSeries::value_at(size_t var, double t, double& out)
{
    auto& h = history_[var];
    while (h.size() > 1 && h[1].t <= t)
        h.pop_front();
    if (h.empty())
        return false;
    if (h.front().t <= t)
    {
        out = h.front().value;
        return true;
    }
    if (h.back().t <= t + kMaxSkewSeconds)
        return false;   // its first sample is later than this one
    out = h.back().value;
    return true;
}

void ExpressionSeries::push(size_t var, double t, double value)
{
    if (var >= held_.size() || !std::isfinite(t))
        return;
    pending_.push_back(Event{t, static_cast<uint32_t>(var), value});
}

void ExpressionSeries::reset()
{
    pending_.clear();
    engine_.reset_state();
    std::fill(held_.begin(), held_.end(), std::numeric_limits<double>::quiet_NaN());
    for (auto& h : history_)
        h.clear();
    has_last_ = false;
    in_line_  = false;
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
            if (e.var == 0)
            {
                held_[0] = e.value;
                driving  = true;
            }
            else
            {
                hold(e.var, e.t, e.value);
            }
        }
        i = j;

        if (!driving)
            continue;

        // The driving clock restarted: the others keep their newest value until they send
        // again on the new clock.
        if (has_last_ && t < last_t_ - kMaxSkewSeconds)
        {
            for (auto& h : history_)
                if (!h.empty() && h.back().t > t)
                    h = {Sample{-std::numeric_limits<double>::infinity(), h.back().value}};
        }

        bool complete = true;
        for (size_t v = 1; v < held_.size(); ++v)
            complete = value_at(v, t, held_[v]) && complete;
        if (!complete)
            continue;

        // The driving clock went backwards: what deriv / integ / lowpass
        // remember belongs to another run.
        if (has_last_ && t < last_t_)
            engine_.reset_state();
        last_t_   = t;
        has_last_ = true;

        const double value = engine_.evaluate_values(held_, t);
        // One NaN per run: the line breaks there.
        if (std::isfinite(value))
            out.push_back(ExpressionPoint{t, value});
        else if (in_line_)
            out.push_back(ExpressionPoint{t, std::numeric_limits<double>::quiet_NaN()});
        in_line_ = std::isfinite(value);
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
