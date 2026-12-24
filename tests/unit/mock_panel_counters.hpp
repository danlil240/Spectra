#pragma once

// Host-owned counters shared by mock_panel_plugin and test_plugin_panels.  The
// plugin writes them through a pointer the test hands it (mock_panel_bind),
// so they stay readable after the library is unloaded.

#include <cstdint>

struct MockPanelCounters
{
    int32_t draw_calls     = 0;
    int32_t command_calls  = 0;
    int32_t fail           = 0;         // 1: the draw function and the command throw
    void*   last_context   = nullptr;   // imgui_context passed to the draw function
    void*   last_user_data = nullptr;
    // Return codes of the registrations made in spectra_plugin_init.
    int32_t panel_rc           = 99;
    int32_t bad_imgui_rc       = 99;
    int32_t duplicate_rc       = 99;
    int32_t null_desc_rc       = 99;
    int32_t menu_rc            = 99;
    int32_t unknown_command_rc = 99;
    int32_t bad_path_rc        = 99;
};

// Exported by the plugin: void mock_panel_bind(MockPanelCounters*).
using MockPanelBindFn = void (*)(MockPanelCounters*);
