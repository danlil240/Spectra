// A native plugin for the loader tests.  Built in the same tree, linked to no
// Spectra library: every Spectra symbol resolves from the test executable.
// Per window it adds a panel, a menu with an item, a command, a Data sidebar
// provider, a scene callback and a background tick; per process a file
// handler for ".mockext".  Counters are read by the test through dlsym.

#include <imgui.h>

#include <map>
#include <memory>
#include <string>

#include "spectra/build_id.hpp"
#include "ui/app/file_open_handlers.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/data_sidebar/data_provider.hpp"
#include "ui/data_sidebar/data_sidebar_model.hpp"
#include "ui/shell/menu_bar.hpp"
#include "ui/shell/panel.hpp"
#include "ui/shell/panel_registry.hpp"
#include "ui/workspace/native_plugin.hpp"

using namespace spectra;

namespace
{
int         g_attach = 0, g_detach = 0, g_shutdown = 0, g_files = 0;
std::string g_problem;

class MockProvider final : public ui::data_sidebar::DataProvider
{
   public:
    std::string_view id() const override { return "mock"; }
    std::string_view title() const override { return "Mock"; }
    void             list_sources(std::vector<ui::data_sidebar::DataSource>&) override {}
    ui::data_sidebar::PlotResult plot_field(uint64_t,
                                            uint64_t,
                                            const ui::data_sidebar::PlotTarget&) override
    {
        return {false, "mock"};
    }
};

class MockPlugin final : public NativePlugin
{
   public:
    explicit MockPlugin(NativePluginHost& host) : host_(host)
    {
        file_handler_ = host_.file_open_handlers().add({"mockext"},
                                                       false,
                                                       [](uint32_t, const std::string&)
                                                       {
                                                           ++g_files;
                                                           return true;
                                                       });
    }

    void attach_window(WindowHost& w) override
    {
        ++g_attach;
        Window&              s = windows_[w.window_id()];
        ui::shell::PanelInfo info;
        info.id              = "mock.panel";
        info.title           = "Mock Panel";
        info.slot            = ui::shell::DockSlot::Right;
        info.default_visible = true;
        w.panels().add(std::make_unique<ui::shell::CallbackPanel>(
            info,
            [](bool* open)
            {
                // ImGui resolves from the executable: the host's own context.
                if (ImGui::Begin("Mock Panel", open))
                    ImGui::TextUnformatted("Native mock plugin");
                ImGui::End();
            }));
        w.commands().register_command("mock.hello", "Hello", [] {});
        ui::shell::MenuAction item;
        item.label      = "Hello";
        item.command_id = "mock.hello";
        w.menu_bar().menu("Mock").add(item);
        s.provider = w.data_sidebar().add_provider(std::make_unique<MockProvider>());
        s.scene    = w.add_scene_render_callback([](Renderer&) {});
        s.tick     = w.add_background_tick([] { return false; });
        s.drop     = w.add_canvas_drop_target("MOCK_DROP", [](const void*, size_t, Axes*) {});
    }

    void detach_window(WindowHost& w) override
    {
        ++g_detach;
        const auto it = windows_.find(w.window_id());
        if (it == windows_.end())
            return;
        w.panels().remove("mock.panel");
        w.commands().unregister_command("mock.hello");
        w.menu_bar().remove_menu("Mock");
        w.data_sidebar().remove_provider(it->second.provider);
        w.remove_scene_render_callback(it->second.scene);
        w.remove_background_tick(it->second.tick);
        w.remove_canvas_drop_target(it->second.drop);
        windows_.erase(it);
    }

    void shutdown() override
    {
        ++g_shutdown;
        host_.file_open_handlers().remove(file_handler_);
    }

    std::string problem() const override { return g_problem; }

   private:
    struct Window
    {
        ui::data_sidebar::DataProvider* provider = nullptr;
        uint64_t                        scene    = 0;
        uint64_t                        tick     = 0;
        uint64_t                        drop     = 0;
    };
    NativePluginHost&          host_;
    std::map<uint32_t, Window> windows_;
    uint64_t                   file_handler_ = 0;
};

NativePluginCreateResult create(NativePluginHost& host)
{
    return {std::make_unique<MockPlugin>(host), {}};
}

const SpectraNativePluginEntry kEntry{SPECTRA_BUILD_ID, &create};
}   // namespace

extern "C" SPECTRA_PLUGIN_API const SpectraNativePluginEntry* spectra_native_plugin_entry()
{
    return &kEntry;
}
extern "C" SPECTRA_PLUGIN_API int mock_native_attach_count()
{
    return g_attach;
}
extern "C" SPECTRA_PLUGIN_API int mock_native_detach_count()
{
    return g_detach;
}
extern "C" SPECTRA_PLUGIN_API int mock_native_shutdown_count()
{
    return g_shutdown;
}
extern "C" SPECTRA_PLUGIN_API int mock_native_file_count()
{
    return g_files;
}
extern "C" SPECTRA_PLUGIN_API void mock_native_set_problem(const char* text)
{
    g_problem = text ? text : "";
}
