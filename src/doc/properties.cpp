// Setting some properties of a node by their IDs (see doc_state.hpp).

#include <algorithm>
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
#include <spectra/series_stats.hpp>

#include "doc/doc_state.hpp"

namespace spectra::doc
{

namespace
{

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
    if (!src)
        return false;
    S now = capture(node);
    copy_props(now, *src, props);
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
