#pragma once

#include <cstdint>
#include <memory>

#include "ui/workspace/native_plugin.hpp"

namespace spectra
{
struct WindowUIContext;

// WindowHost over one window's UI context, for native plugins.  nullptr when
// the context has no app shell, ImGui or figure manager (headless, previews).
std::unique_ptr<WindowHost> make_window_host(uint32_t         window_id,
                                             WindowUIContext& ui,
                                             Backend&         backend);

}   // namespace spectra
