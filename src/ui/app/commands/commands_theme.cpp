// commands_theme.cpp — Theme and data palette command descriptors.
//
// One "theme.<id>" command per registered theme and one "palette.<id>"
// command per registered data palette, so the command palette lists them all,
// plus "theme.toggle", which switches between the last-used dark and light
// themes.  A theme or palette chosen here is the same choice as in Settings: it
// is remembered, and it is no undo step (the look is the app's, in no figure's
// document, and a step would drop what can be redone).  "view.cvd.<type>"
// commands set the colour vision deficiency preview (a view-only setting).

#include <cmath>
#include <iterator>
#include "command_context.hpp"
#include "command_descriptor.hpp"

#include "ui/app/window_ui_context.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/settings/settings_store.hpp"
    #include "ui/theme/icons.hpp"
    #include "ui/theme/theme.hpp"
#endif

#include <string>

namespace spectra
{

#ifdef SPECTRA_USE_IMGUI
namespace
{

uint16_t theme_icon(const ui::ThemeManager& tm, const std::string& id)
{
    switch (tm.theme_kind(id))
    {
        case ui::ThemeKind::Light:
            return static_cast<uint16_t>(ui::Icon::Sun);
        case ui::ThemeKind::HighContrast:
            return static_cast<uint16_t>(ui::Icon::Contrast);
        case ui::ThemeKind::Dark:
            break;
    }
    return static_cast<uint16_t>(ui::Icon::Moon);
}

// Switch to @p theme and remember it; @p store may be null.
void switch_theme(ui::ThemeManager&            tm,
                  ui::settings::SettingsStore* store,
                  const std::string&           theme)
{
    if (store)
        ui::settings::select_theme(tm, *store, theme);
    else
    {
        tm.set_theme(theme);
        tm.reset_glass_defaults();
    }
    tm.apply_to_imgui();
}

}   // namespace
#endif

std::vector<CommandDescriptor> make_theme_commands(CommandContext& ctx)
{
    std::vector<CommandDescriptor> cmds;

#ifdef SPECTRA_USE_IMGUI
    auto& ui_ctx = ctx.ui_ctx;
    auto* tm_ptr = ui_ctx.theme_mgr;
    if (!tm_ptr)
        return cmds;
    auto& tm = *tm_ptr;
    tm.ensure_initialized();
    // WindowUIContext::settings_store may be attached after the commands are
    // built, so look it up when a command runs.
    WindowUIContext* ui_ptr = &ui_ctx;

    for (const std::string& id : tm.available_themes())
    {
        const std::string name = tm.display_name(id);
        cmds.push_back({"theme." + id,
                        "Switch to " + name + " Theme",
                        "",
                        "Theme",
                        theme_icon(tm, id),
                        [tm_ptr, ui_ptr, id]()
                        { switch_theme(*tm_ptr, ui_ptr->settings_store, id); }});
    }

    cmds.push_back(
        {"theme.toggle",
         "Toggle Dark/Light Theme",
         "",
         "Theme",
         static_cast<uint16_t>(ui::Icon::Contrast),
         [tm_ptr, ui_ptr]()
         { switch_theme(*tm_ptr, ui_ptr->settings_store, tm_ptr->toggle_theme_target()); }});

    for (const std::string& id : tm.available_data_palettes())
    {
        const std::string name = tm.data_palette_label(id);
        cmds.push_back(
            {"palette." + id,
             "Use " + name + " Data Palette",
             "",
             "Theme",
             static_cast<uint16_t>(ui::Icon::Palette),
             [tm_ptr, ui_ptr, id]()
             {
                 if (ui_ptr->settings_store)
                     ui::settings::select_data_palette(*tm_ptr, *ui_ptr->settings_store, id);
                 else
                     tm_ptr->set_data_palette(id);
             }});
    }

    // UI scale steps (the Settings -> Appearance list); saved like a choice there.
    {
        auto step_scale = [tm_ptr, ui_ptr](int direction)
        {
            static constexpr int k_scales[] = {75, 90, 100, 110, 125, 150, 175, 200};
            const int cur = static_cast<int>(std::lround(tm_ptr->user_ui_scale() * 100.0f));
            int       pct = 100;
            if (direction > 0)
            {
                pct = k_scales[std::size(k_scales) - 1];
                for (int v : k_scales)
                    if (v > cur)
                    {
                        pct = v;
                        break;
                    }
            }
            else if (direction < 0)
            {
                pct = k_scales[0];
                for (int v : k_scales)
                    if (v < cur)
                        pct = v;
            }
            tm_ptr->set_ui_scale(static_cast<float>(pct) / 100.0f);
            if (ui_ptr->settings_store)
            {
                ui_ptr->settings_store->data_mut().ui_scale = tm_ptr->user_ui_scale();
                ui_ptr->settings_store->notify_change();
            }
            ui_ptr->toasts.info_replacing("ui_scale", "UI scale " + std::to_string(pct) + "%");
        };
        cmds.push_back({"view.ui_scale_increase",
                        "Increase UI Scale",
                        "Ctrl+=",
                        "View",
                        static_cast<uint16_t>(ui::Icon::ZoomIn),
                        [step_scale]() { step_scale(+1); }});
        cmds.push_back({"view.ui_scale_decrease",
                        "Decrease UI Scale",
                        "Ctrl+-",
                        "View",
                        static_cast<uint16_t>(ui::Icon::ZoomIn),
                        [step_scale]() { step_scale(-1); }});
        cmds.push_back({"view.ui_scale_reset",
                        "Reset UI Scale (100%)",
                        "Ctrl+0",
                        "View",
                        static_cast<uint16_t>(ui::Icon::ZoomIn),
                        [step_scale]() { step_scale(0); }});
    }

    // Colour vision deficiency preview (view only; never exported).
    for (ui::CVDType type : {ui::CVDType::None,
                             ui::CVDType::Protanopia,
                             ui::CVDType::Deuteranopia,
                             ui::CVDType::Tritanopia,
                             ui::CVDType::Achromatopsia})
    {
        const std::string label = type == ui::CVDType::None
                                      ? std::string("Color Vision Preview: Off")
                                      : std::string("Preview as ") + ui::cvd_type_label(type);
        cmds.push_back({std::string("view.cvd.") + ui::cvd_type_id(type),
                        label,
                        "",
                        "View",
                        static_cast<uint16_t>(ui::Icon::Eye),
                        [tm_ptr, type]() { tm_ptr->set_cvd_preview(type); }});
    }
#else
    (void)ctx;
#endif

    return cmds;
}

}   // namespace spectra
