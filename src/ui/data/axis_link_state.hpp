#pragma once

// axis_link_state.hpp — the axis links of a window as saved with a workspace
// or layout (WorkspaceData::axis_link_state).
//
// Members are saved by position: 2D axes are counted over the figures' axes(),
// 3D axes over their all_axes(), figures in saved order.  How many of each a
// figure had is saved too, so links still find their axes when one of the
// figures could not be loaded.

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <spectra/fwd.hpp>

namespace spectra
{

std::string capture_axis_links(const AxisLinkManager&            mgr,
                               const std::vector<const Figure*>& figures);

// @p figures has one entry per saved figure, null for one that did not load.
// With @p keep_existing the saved links join those already in @p mgr (a file
// opened next to other figures), else they replace them.
void restore_axis_links(AxisLinkManager&            mgr,
                        const std::string&          state,
                        const std::vector<Figure*>& figures,
                        bool                        keep_existing);

// The plots of @p figure whose x axes are linked, by their positions in axes():
// one entry per group with at least two of them.
std::vector<std::vector<size_t>> linked_x_plots(const AxisLinkManager& mgr, const Figure& figure);

// Which axes are linked on what, whatever the groups are called.
uint64_t axis_links_fingerprint(const AxisLinkManager&                                 mgr,
                                const std::vector<std::pair<uint64_t, const Figure*>>& figures);

}   // namespace spectra
