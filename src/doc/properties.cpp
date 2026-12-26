// Setting some properties of a node by their IDs (see doc_state.hpp).

#include <algorithm>
#include <cmath>
#include <spectra/annotation.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "doc/doc_state.hpp"
#include "doc/state_util.hpp"

namespace spectra::doc
{

namespace
{

// What the C++ setters of @p props change besides them, in @p now (the
// state of @p node with @p props copied in).  Most change nothing else.
template <class S, class Prop, class Node>
void follow_setters(S& /*now*/, const std::vector<Prop>& /*props*/, const Node& /*node*/)
{
}

// Axes::autoscale_mode() drops the explicit limits when it sets an automatic
// mode, and fixes the shown ones when it switches to Manual: so does a set of
// AutoscaleMode, for each axis whose limits the same set does not give.
void follow_setters(fb::AxesStateT& now, const std::vector<AxesProp>& props, const Axes& node)
{
    const auto has = [&](AxesProp p)
    { return std::find(props.begin(), props.end(), p) != props.end(); };
    if (!has(AxesProp::AutoscaleMode))
        return;
    const bool manual = now.autoscale_mode == fb::AutoscaleMode::Manual;
    if (manual && node.autoscale_mode() == AutoscaleMode::Manual)
        return;   // no switch
    const auto follow = [&](AxesProp prop, std::unique_ptr<fb::Limits>& limits, AxisLimits shown)
    {
        if (has(prop))
            return;
        if (!manual)
            limits.reset();
        else if (!limits)
            limits = detail::limits_state(shown);
    };
    follow(AxesProp::XLimits, now.x_limits, node.x_limits());
    follow(AxesProp::YLimits, now.y_limits, node.y_limits());
}

// Limits that are not numbers draw nothing: Axes::xlim() ignores them, and a
// client that sends them gets an error.
bool finite(const fb::Limits* l)
{
    return !l || (std::isfinite(l->lower()) && std::isfinite(l->upper()));
}
template <class S>
bool values_fit(const S&)
{
    return true;
}
bool values_fit(const fb::AxesStateT& s)
{
    return finite(s.x_limits.get()) && finite(s.y_limits.get());
}
bool values_fit(const fb::Axes3DStateT& s)
{
    return finite(s.x_limits.get()) && finite(s.y_limits.get()) && finite(s.z_limits.get());
}

template <class S, class Node>
bool set_node(Node& node, std::span<const uint16_t> ids, std::span<const uint8_t> state)
{
    using Prop              = typename StateTraits<S>::Prop;
    const auto&       table = StateTraits<S>::props;
    std::vector<Prop> props;
    props.reserve(ids.size());
    for (const uint16_t id : ids)
    {
        if (std::none_of(table.begin(),
                         table.end(),
                         [id](const PropInfo& p) { return p.id == id; }))
            return false;
        props.push_back(static_cast<Prop>(id));
    }
    const auto src = decode<S>(state);
    if (!src || !values_fit(*src))
        return false;
    S now = capture(node);
    copy_props(now, *src, props);
    follow_setters(now, props, node);
    apply(now, node);
    return true;
}

}   // namespace

bool set_properties(Figure& figure, std::span<const uint16_t> props, std::span<const uint8_t> state)
{
    return set_node<fb::FigureStateT>(figure, props, state);
}

bool set_properties(Axes& axes, std::span<const uint16_t> props, std::span<const uint8_t> state)
{
    return set_node<fb::AxesStateT>(axes, props, state);
}

bool set_properties(Axes3D& axes, std::span<const uint16_t> props, std::span<const uint8_t> state)
{
    return set_node<fb::Axes3DStateT>(axes, props, state);
}

bool set_properties(TextAnnotation&           annotation,
                    std::span<const uint16_t> props,
                    std::span<const uint8_t>  state)
{
    return set_node<fb::AnnotationStateT>(annotation, props, state);
}

bool set_properties(Series& series, std::span<const uint16_t> props, std::span<const uint8_t> state)
{
    return set_node<fb::SeriesStateT>(series, props, state);
}

bool set_kind_properties(Series&                   series,
                         std::span<const uint16_t> props,
                         std::span<const uint8_t>  state)
{
    // In capture_kind()'s order: the first type that matches.
#define SPECTRA_SET_KIND(State, Class)           \
    if (auto* p = dynamic_cast<Class*>(&series)) \
        return set_node<fb::State##T>(*p, props, state);
    SPECTRA_DOC_SERIES_KIND(SPECTRA_SET_KIND)
#undef SPECTRA_SET_KIND
    return false;
}

}   // namespace spectra::doc
