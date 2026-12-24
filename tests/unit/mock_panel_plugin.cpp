// mock_panel_plugin.cpp — test-only C plugin (API 2.3) that adds a panel and a
// menu item to the host window.  Loaded by test_plugin_panels.

#include <imgui.h>

#include <stdexcept>

#include "mock_panel_counters.hpp"
#include "ui/workspace/plugin_api.hpp"

using namespace spectra;

namespace
{
MockPanelCounters* g_counters = nullptr;
MockPanelCounters  g_init_rcs;   // return codes from init, copied on bind

void draw_hello(void* user_data, void* imgui_context)
{
    if (!g_counters)
        return;
    ++g_counters->draw_calls;
    g_counters->last_context   = imgui_context;
    g_counters->last_user_data = user_data;
    if (g_counters->fail)
    {
        ImGui::PushID("left open");
        ImGui::BeginChild("left open");
        throw std::runtime_error("panel failed");
    }
}

void run_hello(void* /*user_data*/)
{
    if (!g_counters)
        return;
    ++g_counters->command_calls;
    if (g_counters->fail)
        throw std::runtime_error("command failed");
}
}   // namespace

extern "C"
{
    SPECTRA_PLUGIN_API void mock_panel_bind(MockPanelCounters* counters)
    {
        g_counters = counters;
        if (!counters)
            return;
        counters->panel_rc           = g_init_rcs.panel_rc;
        counters->bad_imgui_rc       = g_init_rcs.bad_imgui_rc;
        counters->duplicate_rc       = g_init_rcs.duplicate_rc;
        counters->null_desc_rc       = g_init_rcs.null_desc_rc;
        counters->menu_rc            = g_init_rcs.menu_rc;
        counters->unknown_command_rc = g_init_rcs.unknown_command_rc;
        counters->bad_path_rc        = g_init_rcs.bad_path_rc;
    }

    SPECTRA_PLUGIN_API int spectra_plugin_init(const SpectraPluginContext* ctx,
                                               SpectraPluginInfo*          info)
    {
        info->name              = "MockPanelPlugin";
        info->version           = "1.0.0";
        info->author            = "Test";
        info->description       = "Adds a panel and a menu item";
        info->api_version_major = 2;
        info->api_version_minor = 3;

        if (!spectra_plugin_api_at_least(ctx, 2, 3) || !ctx->panel_registry)
            return 0;

        SpectraCommandDesc cmd{};
        cmd.id       = "mock.hello.run";
        cmd.label    = "Say hello";
        cmd.category = "Mock";
        cmd.callback = run_hello;
        spectra_register_command(ctx->command_registry, &cmd);

        SpectraPanelDesc panel{};
        panel.id                = "mock.hello";
        panel.title             = "Mock Hello";
        panel.category          = "Mock";
        panel.slot              = SPECTRA_DOCK_RIGHT;
        panel.default_visible   = 1;
        panel.imgui_version     = IMGUI_VERSION_NUM;
        panel.draw              = draw_hello;
        panel.user_data         = reinterpret_cast<void*>(0x1234);
        g_init_rcs.panel_rc     = spectra_register_panel(ctx->panel_registry, &panel);
        g_init_rcs.duplicate_rc = spectra_register_panel(ctx->panel_registry, &panel);

        SpectraPanelDesc bad    = panel;
        bad.id                  = "mock.bad";
        bad.imgui_version       = IMGUI_VERSION_NUM + 1;
        g_init_rcs.bad_imgui_rc = spectra_register_panel(ctx->panel_registry, &bad);
        g_init_rcs.null_desc_rc = spectra_register_panel(ctx->panel_registry, nullptr);

        g_init_rcs.menu_rc =
            spectra_register_menu_item(ctx->menu_registry, "Mock/Tools/Hello", "mock.hello.run");
        g_init_rcs.unknown_command_rc =
            spectra_register_menu_item(ctx->menu_registry, "Mock/Nope", "mock.nope");
        g_init_rcs.bad_path_rc =
            spectra_register_menu_item(ctx->menu_registry, "NoItem", "mock.hello.run");
        return 0;
    }

    SPECTRA_PLUGIN_API void spectra_plugin_shutdown()
    {
        g_counters = nullptr;
    }
}
