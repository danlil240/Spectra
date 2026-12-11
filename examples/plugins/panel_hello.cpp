// panel_hello.cpp — Example plugin: a docked panel and a menu item (API v2.3).
//
// Adds a "Hello" panel that docks on the right of the main window, a
// "Say Hello" command, and a Tools > Say Hello menu item that runs it.  The
// panel counts how often the command ran.
//
// Build:  cmake --build build --target panel_hello
// Load:   Place the resulting .so in ~/.config/spectra/plugins/ or load
//         manually via the Plugin Manager UI.
//
// The panel is drawn with ImGui.  Build the plugin against the same ImGui
// version as Spectra (IMGUI_VERSION_NUM is checked at registration), and make
// the host's ImGui context current before drawing: a plugin that links its
// own copy of ImGui has its own current-context pointer.

#include <imgui.h>

#include "ui/workspace/plugin_api.hpp"

using namespace spectra;

namespace
{
int g_hellos = 0;

void say_hello(void* /*user_data*/)
{
    ++g_hellos;
}

void draw_hello_panel(void* /*user_data*/, void* imgui_context)
{
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(imgui_context));
    ImGui::TextUnformatted("Hello from a plugin panel.");
    ImGui::Text("Tools > Say Hello ran %d times.", g_hellos);
    if (ImGui::Button("Reset"))
        g_hellos = 0;
}
}   // namespace

extern "C"
{
    SPECTRA_PLUGIN_API int spectra_plugin_init(const SpectraPluginContext* ctx,
                                               SpectraPluginInfo*          info)
    {
        info->name              = "Panel: Hello";
        info->version           = "1.0.0";
        info->author            = "Spectra Examples";
        info->description       = "Adds a docked panel and a Tools menu item";
        info->api_version_major = 2;
        info->api_version_minor = 3;

        // Hosts before v2.3 have no panel registry: load without the panel.
        if (!spectra_plugin_api_at_least(ctx, 2, 3) || !ctx->panel_registry)
            return 0;

        SpectraCommandDesc cmd{};
        cmd.id       = "hello.say";
        cmd.label    = "Say Hello";
        cmd.category = "Hello";
        cmd.callback = say_hello;
        if (spectra_register_command(ctx->command_registry, &cmd) != 0)
            return 1;

        SpectraPanelDesc panel{};
        panel.id              = "hello.panel";
        panel.title           = "Hello";
        panel.category        = "Hello";
        panel.slot            = SPECTRA_DOCK_RIGHT;
        panel.default_visible = 1;
        panel.imgui_version   = IMGUI_VERSION_NUM;
        panel.draw            = draw_hello_panel;
        if (spectra_register_panel(ctx->panel_registry, &panel) != 0)
            return 1;

        spectra_register_menu_item(ctx->menu_registry, "Tools/Say Hello", "hello.say");
        return 0;
    }

    SPECTRA_PLUGIN_API void spectra_plugin_shutdown() {}
}
