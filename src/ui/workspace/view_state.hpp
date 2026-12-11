#pragma once

// view_state.hpp — the view of a window's figures (axis limits, 3D cameras).
//
// Panning and zooming are not edits of a document: they neither mark it
// modified nor ask to be saved.  DocumentSession keeps the last view of a
// saved document in a small file next to its autosaves instead, and File >
// Open applies it again, so a reopened workspace looks the way it was left.

#include <cstdint>
#include <spectra/fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

// Hash of everything capture_view_state() writes.
uint64_t view_fingerprint(const std::vector<const Figure*>& figures);

// Text form of the view of @p figures (tab order), full double precision.
std::string capture_view_state(const std::vector<const Figure*>& figures);

// Applies @p text to @p figures.  Nothing is changed (and false returned)
// unless the figure count and every figure's axes match the captured ones.
bool apply_view_state(std::string_view text, const std::vector<Figure*>& figures);

}   // namespace spectra
