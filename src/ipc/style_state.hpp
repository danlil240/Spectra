// style_state.hpp — plot styles (StyleSheet) over IPC: a figure's built-in
// plot style travels by name (DiffOp SET_FIGURE_STYLE); the window applies it
// with Figure::apply_style().

#pragma once

#include <string>
#include <string_view>

#include "message.hpp"

namespace spectra::ipc
{

inline DiffOp make_figure_style_op(uint64_t figure_id, std::string_view name)
{
    DiffOp op;
    op.type      = DiffOp::Type::SET_FIGURE_STYLE;
    op.figure_id = figure_id;
    op.str_val   = std::string(name);
    return op;
}

}   // namespace spectra::ipc
